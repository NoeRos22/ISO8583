#include "session.hpp"
#include "logger.hpp"
#include "iso8583_parser.hpp"
#include "database.hpp"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <algorithm>
#include <unistd.h>
namespace payment_gateway {
void Session::observe_frames(std::string& pending,const char* data,std::size_t size,const char* direction) {
    constexpr std::size_t header_size=2;
    constexpr std::size_t max_frame_size=65535;
    pending.append(data,size);
    static const Iso8583Parser parser{};
    while(pending.size()>=header_size) {
        const auto b0=static_cast<unsigned char>(pending[0]);
        const auto b1=static_cast<unsigned char>(pending[1]);
        const std::size_t length=(static_cast<std::size_t>(b0)<<8U)|b1;
        if(length==0 || length>max_frame_size){log(std::string(direction)+" invalid frame length");pending.clear();return;}
        if(pending.size()-header_size<length)return;
        const std::string payload=pending.substr(header_size,length);
        try {
            const auto message=parser.parse(payload);
            const auto count=std::count(message.present.begin(),message.present.end(),true);
            log(std::string(direction)+" ISO8583 MTI="+message.mti+" fields="+std::to_string(count));
            // DAY 4: persist financial operations. Best effort: any database
            // error is logged and the original bytes are still forwarded.
            // Only DE4/11/13/37/39/42/49 are read; PAN, Track 2, PIN, DE55
            // and the raw wire are never stored or logged.
            try {
                // MTI -> {operation, is_request}. Anything else (0800/0810...) is ignored.
                static const std::map<std::string,std::pair<const char*,bool>> kFinancial{
                    {"0100",{"AUTHORIZATION",true}},{"0110",{"AUTHORIZATION",false}},
                    {"0200",{"FINANCIAL",true}},    {"0210",{"FINANCIAL",false}},
                    {"0220",{"ADVICE",true}},       {"0230",{"ADVICE",false}},
                    {"0420",{"REVERSAL",true}},     {"0430",{"REVERSAL",false}}};
                // Same database file for every worker, read once.
                static const std::string db_path=[]{const char* p=std::getenv("ISO8583_DB_PATH");return std::string(p?p:"");}();
                const auto digits=[](const std::string& v){return !v.empty() && std::all_of(v.begin(),v.end(),[](char c){return c>='0'&&c<='9';});};
                const auto kind=kFinancial.find(message.mti);
                if(kind!=kFinancial.end() && !db_path.empty()) {
                    const std::string& stan=message.fields[11];
                    const std::string& rrn=message.fields[37];
                    const std::string& mmdd=message.fields[13];
                    if(!message.present[11] || !message.present[37] || !message.present[13] || !digits(stan) || rrn.empty() || mmdd.size()!=4 || !digits(mmdd))
                        throw std::runtime_error("missing or invalid STAN/RRN/DE13, not persisted");
                    const int month=std::stoi(mmdd.substr(0,2)), day=std::stoi(mmdd.substr(2,2));
                    if(month<1 || month>12 || day<1 || day>31) throw std::runtime_error("invalid DE13, not persisted");
                    // UTC now; DE13 has no year, so a month more than 6 away
                    // from the current one is across the year boundary.
                    const std::time_t now=std::time(nullptr);
                    std::tm utc{}; gmtime_r(&now,&utc);
                    int year=utc.tm_year+1900;
                    if(month-(utc.tm_mon+1)>6) --year; else if((utc.tm_mon+1)-month>6) ++year;
                    char date[48]; std::snprintf(date,sizeof date,"%04d-%02d-%02d",year,month,day);
                    char stamp[48]; std::strftime(stamp,sizeof stamp,"%Y-%m-%dT%H:%M:%SZ",&utc);
                    const char* operation=kind->second.first;
                    // One connection per worker: each serve_client() runs on its own thread.
                    thread_local std::unique_ptr<Database> db;
                    if(!db) db=std::make_unique<Database>(db_path);
                    // BEGIN IMMEDIATE: one writer at a time, no lost updates.
                    auto tx=db->begin_transaction();
                    int changed=0;
                    if(kind->second.second) {
                        // Request: insert one PENDING row unless this attempt already exists.
                        std::string merchant=message.present[42]?message.fields[42]:"";
                        merchant.erase(merchant.find_last_not_of(' ')+1);
                        const bool has_amount=message.present[4] && digits(message.fields[4]);
                        auto st=db->prepare(
                            "INSERT INTO transactions (stan, rrn, transaction_date, merchant_ref, operation,"
                            " amount_minor, currency, status, created_at) "
                            "SELECT :stan, :rrn, :day, NULLIF(:merchant, ''), :operation,"
                            " CASE WHEN :has_amount = 1 THEN :amount END, NULLIF(:currency, ''), 'PENDING', :now "
                            "WHERE NOT EXISTS (SELECT 1 FROM transactions WHERE stan = :stan AND rrn = :rrn"
                            " AND transaction_date = :day AND operation = :operation)");
                        st.bind(":stan",stan); st.bind(":rrn",rrn); st.bind(":day",std::string_view(date));
                        st.bind(":operation",std::string_view(operation)); st.bind(":merchant",merchant);
                        st.bind(":has_amount",std::int64_t{has_amount?1:0});
                        st.bind(":amount",std::int64_t{has_amount?std::stoll(message.fields[4]):0});
                        st.bind(":currency",message.present[49]?message.fields[49]:std::string());
                        st.bind(":now",std::string_view(stamp));
                        st.step();
                        changed=db->changes();
                    } else if(message.present[39]) {
                        // Response: complete the matching PENDING row. A duplicate
                        // response matches nothing, so an outcome is never overwritten.
                        const std::string& outcome=message.fields[39];
                        auto st=db->prepare(
                            "UPDATE transactions SET status = :status, outcome_code = :outcome, completed_at = :now "
                            "WHERE stan = :stan AND rrn = :rrn AND transaction_date = :day"
                            " AND operation = :operation AND status = 'PENDING'");
                        st.bind(":status",std::string_view(outcome=="00"?"APPROVED":"DECLINED"));
                        st.bind(":outcome",outcome); st.bind(":now",std::string_view(stamp));
                        st.bind(":stan",stan); st.bind(":rrn",rrn); st.bind(":day",std::string_view(date));
                        st.bind(":operation",std::string_view(operation));
                        st.step();
                        changed=db->changes();
                    }
                    tx.commit();
                    log(std::string(operation)+" stan="+stan+" rrn="+rrn+" date="+date+
                        (changed==1?" stored":" unchanged (duplicate or no pending match)"));
                }
            } catch(const std::exception& error) {log(std::string("persistence skipped, forwarding continues: ")+error.what());}
        } catch(const ParseError& error) {log(std::string(direction)+" unparsed ISO8583 frame: "+error.what());}
        pending.erase(0,header_size+length);
    }
}
Session::Session(asio::io_context& io,tcp::endpoint destination)
    : client_(io),authorizer_(io),destination_(destination) {}
tcp::socket& Session::client(){return client_;}
void Session::start() {
    boost::system::error_code error;
    authorizer_.connect(destination_,error);
    if(error){log("Authorizer connection failed: "+error.message());stop();return;}
    read_client();read_authorizer();
}
void Session::read_client() {
    auto self=shared_from_this();
    client_.async_read_some(asio::buffer(to_authorizer_),[self](const boost::system::error_code& error,std::size_t bytes){
        if(self->stopped_)return;
        if(error==asio::error::eof){self->client_eof_=true;self->half_close(self->authorizer_);self->finish_if_done();}
        else if(error){self->stop();}
        else {
            self->observe_frames(self->pending_requests_,self->to_authorizer_.data(),bytes,"request");
            asio::async_write(self->authorizer_,asio::buffer(self->to_authorizer_.data(),bytes),[self](const boost::system::error_code& write_error,std::size_t){
                if(write_error)self->stop();
                else if(!self->stopped_)self->read_client();
            });
        }
    });
}
void Session::read_authorizer() {
    auto self=shared_from_this();
    authorizer_.async_read_some(asio::buffer(to_client_),[self](const boost::system::error_code& error,std::size_t bytes){
        if(self->stopped_)return;
        if(error==asio::error::eof){self->authorizer_eof_=true;self->half_close(self->client_);self->finish_if_done();}
        else if(error){self->stop();}
        else {
            self->observe_frames(self->pending_responses_,self->to_client_.data(),bytes,"response");
            asio::async_write(self->client_,asio::buffer(self->to_client_.data(),bytes),[self](const boost::system::error_code& write_error,std::size_t){
                if(write_error)self->stop();
                else if(!self->stopped_)self->read_authorizer();
            });
        }
    });
}
void Session::half_close(tcp::socket& socket) {
    boost::system::error_code ignored;
    socket.shutdown(tcp::socket::shutdown_send,ignored);
}
void Session::finish_if_done(){if(client_eof_ && authorizer_eof_)stop();}
void Session::stop(){
    if(stopped_)return;
    stopped_=true;
    boost::system::error_code ignored;
    client_.close(ignored);
    authorizer_.close(ignored);
}
void serve_client(tcp::socket::native_handle_type fd,tcp::endpoint destination){
    try {
        asio::io_context io;
        auto session=std::make_shared<Session>(io,destination);
        boost::system::error_code error;
        session->client().assign(tcp::v4(),fd,error);
        if(error){::close(fd);throw std::runtime_error("Socket assignment: "+error.message());}
        session->start();io.run();
    }catch(const std::exception& error){log(std::string("Session failure: ")+error.what());}
}
}