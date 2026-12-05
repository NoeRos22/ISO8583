#include "session.hpp"
#include "logger.hpp"
#include "iso8583_parser.hpp"
#include "policy.hpp"
#include <cctype>
#include <stdexcept>
#include <string>
#include <algorithm>
#include <unistd.h>
#include <ctime>
#include <cstdlib>
#include <cstdint>
#include <memory>
namespace payment_gateway {
namespace {
std::string now_utc() {
    const auto t=std::time(nullptr);
    std::tm tm{};
    gmtime_r(&t,&tm);
    char buffer[32];
    std::strftime(buffer,sizeof(buffer),"%Y-%m-%dT%H:%M:%SZ",&tm);
    return buffer;
}
std::string transaction_date(const std::string& mmdd) {
    if(mmdd.size()!=4 || mmdd.find_first_not_of("0123456789")!=std::string::npos)
        throw DatabaseError("invalid transaction date");
    const int mm=std::stoi(mmdd.substr(0,2)),dd=std::stoi(mmdd.substr(2,2));
    if(mm<1||mm>12||dd<1||dd>31)throw DatabaseError("invalid transaction date");
    std::time_t current=std::time(nullptr);
    std::tm now{};gmtime_r(&current,&now);
    std::tm candidate=now;
    candidate.tm_mon=mm-1;candidate.tm_mday=dd;
    candidate.tm_hour=12;candidate.tm_min=0;candidate.tm_sec=0;
    candidate.tm_isdst=0;
    std::time_t timestamp=timegm(&candidate);
    if(timestamp>current+15552000) candidate.tm_year-=1;
    else if(timestamp<current-15552000)candidate.tm_year+=1;
    candidate.tm_hour=12;
    timestamp=timegm(&candidate);
    std::tm checked{};gmtime_r(&timestamp,&checked);
    if(checked.tm_mon!=mm-1||checked.tm_mday!=dd)throw DatabaseError("invalid transaction date");
    char result[11];std::strftime(result,sizeof(result),"%Y-%m-%d",&checked);
    return result;
}
std::string right_trim(std::string v) {
    while(!v.empty() && v.back()==' ')v.pop_back();
    return v;
}
// --- Day 5 helpers ---
const Iso8583Parser& codec(){static const Iso8583Parser parser{};return parser;}
// Elapsed time on the monotonic clock (never jumps like the wall clock can).
std::string elapsed_ms(std::chrono::steady_clock::time_point start){
    return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-start).count());
}
// Configurable limit in milliseconds, e.g. GATEWAY_UPSTREAM_TIMEOUT_MS=5000.
long env_ms(const char* name,long fallback){
    const char* raw=std::getenv(name);
    if(!raw||!*raw||std::string(raw).find_first_not_of("0123456789")!=std::string::npos||std::string(raw).size()>7)
        return fallback;
    const long value=std::stol(raw);
    return value>0?value:fallback;
}
// Local 0110/0210: only the correlation fields and DE39 (never echo the card number).
std::string local_reply(const ParsedMessage& request,const std::string& code){
    ParsedMessage reply{};
    reply.mti=request.mti=="0100"?"0110":"0210";
    for(const int de:{11,37}){reply.present[de]=true;reply.fields[de]=request.fields[de];}
    reply.present[39]=true;reply.fields[39]=code;
    const std::string payload=codec().compose(reply);
    return std::string{static_cast<char>(payload.size()>>8),static_cast<char>(payload.size()&0xff)}+payload;
}
}
// local_code (Day 5): non-empty for a locally declined request, which is saved
// already final (DECLINED + DE39 + completed_at) instead of PENDING.
void Session::record_transaction(const ParsedMessage& msg, const char* direction, const std::string& local_code) {
    if(!database_)return;
    static constexpr struct {const char* req;const char* response;const char* op;} types[]={
        {"0100","0110","AUTHORIZATION"},
        {"0200","0210","FINANCIAL"},
        {"0220","0230","ADVICE"},
        {"0420","0430","REVERSAL"}
    };
    const bool is_request=std::string(direction)=="request";
    const char* operation=nullptr;
    for(const auto& type:types){
        if(msg.mti==(is_request?type.req:type.response)) {operation=type.op;break;}
    }
    if(!operation)return;
    if(!msg.present[11]||!msg.present[37]||!msg.present[13])return;
    const std::string& stan=msg.fields[11];
    const std::string& rrn=msg.fields[37];
    const std::string day=transaction_date(msg.fields[13]);
    auto tx=database_->begin_transaction();
    if(is_request){
        auto existing=database_->prepare(
            "SELECT id FROM transactions WHERE stan=:stan AND rrn=:rrn "
            "AND transaction_date=:day AND operation=:operation LIMIT 1");
        existing.bind(":stan",std::string_view(stan));
        existing.bind(":rrn",std::string_view(rrn));
        existing.bind(":day",std::string_view(day));
        existing.bind(":operation",std::string_view(operation));
        if(existing.step()) {tx.commit();return;}
        const bool declined=!local_code.empty();
        if(!msg.present[4] && !declined)return;
        // A 30 decline may have no usable amount: store NULL (bound as -1, see NULLIF).
        const bool has_amount=msg.present[4] && msg.fields[4].find_first_not_of("0123456789")==std::string::npos;
        const auto amount=has_amount?static_cast<std::int64_t>(std::stoll(msg.fields[4])):std::int64_t{-1};
        auto insert=database_->prepare(
            "INSERT INTO transactions(stan,rrn,transaction_date,cardholder_ref,merchant_ref,"
            "operation,amount_minor,currency,status,outcome_code,created_at,completed_at) "
            "VALUES(:stan,:rrn,:day,NULL,:merchant,:op,NULLIF(:amount,-1),:currency,:status,"
            "NULLIF(:code,''),:created,NULLIF(:completed,''))");
        insert.bind(":stan",std::string_view(stan));
        insert.bind(":rrn",std::string_view(rrn));
        insert.bind(":day",std::string_view(day));
        insert.bind(":merchant",std::string_view(msg.present[42]?right_trim(msg.fields[42]):""));
        insert.bind(":op",std::string_view(operation));
        insert.bind(":amount",amount);
        insert.bind(":currency",std::string_view(msg.present[49]?msg.fields[49]:""));
        const std::string received=now_utc();
        insert.bind(":created",std::string_view(received));
        insert.bind(":status",std::string_view(declined?"DECLINED":"PENDING"));
        insert.bind(":code",std::string_view(local_code));
        insert.bind(":completed",std::string_view(declined?received:std::string()));
        (void)insert.step();
    } else {
        if(!msg.present[39])return;
        auto update=database_->prepare(
            "UPDATE transactions SET status=:status, outcome_code=:code,completed_at=:completed "
            "WHERE id=(SELECT id FROM transactions WHERE stan=:stan AND rrn=:rrn "
            "AND transaction_date=:day AND operation=:operation ORDER BY id DESC LIMIT 1) "
            "AND status='PENDING'");
        const std::string status=msg.fields[39]=="00"?"APPROVED":"DECLINED";
        update.bind(":status",std::string_view(status));
        update.bind(":code",std::string_view(msg.fields[39]));
        const std::string completed=now_utc();
        update.bind(":completed",std::string_view(completed));
        update.bind(":stan",std::string_view(stan));
        update.bind(":rrn",std::string_view(rrn));
        update.bind(":day",std::string_view(day));
        update.bind(":operation",std::string_view(operation));
        (void)update.step();
    }
    tx.commit();
}

// Day 5: used for authorizer responses only (requests go through handle_request).
// Responses are still relayed exactly as on Day 4; this only observes them.
void Session::observe_frames(std::string& pending,const char* data,std::size_t size,Finished& finished) {
    constexpr std::size_t header_size=2;
    constexpr std::size_t max_frame_size=65535;
    const char* direction="response";
    pending.append(data,size);
    const Iso8583Parser& parser=codec();
    while(pending.size()>=header_size) {
        const auto b0=static_cast<unsigned char>(pending[0]);
        const auto b1=static_cast<unsigned char>(pending[1]);
        const std::size_t length=(static_cast<std::size_t>(b0)<<8U)|b1;
        if(length==0 || length>max_frame_size){log(std::string(direction)+" invalid frame length");pending.clear();return;}
        if(pending.size()-header_size<length)return;
        const std::string payload=pending.substr(header_size,length);
        try {
            const auto message=parser.parse(payload);
            // DAY 4 TODO: persist request/response business data here.
            // Read ISO8583_DB_PATH (same file across workers), own a per-worker
            // Database, and correlate by STAN + RRN + transaction_date.
            // Never block forwarding on SQLite failure or log sensitive fields.
            try { record_transaction(message,direction); }
            catch(const std::exception& error){log(std::string("Database persistence failed: ")+error.what());}
            const auto count=std::count(message.present.begin(),message.present.end(),true);
            log(std::string(direction)+" ISO8583 MTI="+message.mti+" fields="+std::to_string(count));
            // Match the response to its forwarded request: stop its timeout, keep its start time.
            const auto match=in_flight_.find(message.present[11]&&message.present[37]?message.fields[11]+message.fields[37]:"");
            if(match!=in_flight_.end()){
                match->second.timer->cancel();
                const std::string& de39=message.fields[39];
                const bool printable=message.present[39]&&std::all_of(de39.begin(),de39.end(),[](unsigned char c){return std::isalnum(c);});
                finished.emplace_back("mti="+message.mti+" de39="+(printable?de39:"??"),match->second.started);
                in_flight_.erase(match);
            }
        } catch(const ParseError& error) {log(std::string(direction)+" unparsed ISO8583 frame: "+error.what());}
        pending.erase(0,header_size+length);
    }
}
Session::Session(asio::io_context& io,tcp::endpoint destination)
    : client_(io),authorizer_(io),destination_(destination),
      upstream_timeout_(env_ms("GATEWAY_UPSTREAM_TIMEOUT_MS",30000)) {
    const char* path=std::getenv("ISO8583_DB_PATH");
    if(path && *path) {
        try {
            database_=std::make_unique<Database>(path);
            // Bounded database lock wait (400 ms by default), now configurable.
            database_->execute_trusted("PRAGMA busy_timeout="+std::to_string(env_ms("GATEWAY_DB_BUSY_TIMEOUT_MS",400)));
        }
        catch(const std::exception& error){log(std::string("Database unavailable: ")+error.what());}
    }
}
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
        if(error==asio::error::eof){
            // A frame cut off by the client hanging up is never relayed.
            if(!self->pending_requests_.empty()){log("event=truncated_frame closing session");self->stop();return;}
            self->client_eof_=true;self->half_close(self->authorizer_);self->finish_if_done();}
        else if(error){self->stop();}
        else {
            // Day 5: collect bytes and decide only on complete frames
            // (Day 4 forwarded these bytes immediately, before seeing the whole request).
            auto& pending=self->pending_requests_;
            pending.append(self->to_authorizer_.data(),bytes);
            std::string upstream,replies;
            while(!self->closing_ && pending.size()>=2){
                const std::size_t length=(static_cast<std::size_t>(static_cast<unsigned char>(pending[0]))<<8U)
                                         |static_cast<unsigned char>(pending[1]);
                if(length==0){log("event=invalid_frame_length closing session");self->closing_=true;break;}
                if(pending.size()-2<length)break;  // incomplete: wait, leftovers stay buffered
                const std::string frame=pending.substr(0,2+length);
                pending.erase(0,2+length);
                self->handle_request(frame,upstream,replies);
            }
            self->send_batch(std::move(upstream),std::move(replies));
        }
    });
}

// Decides one complete frame: forward the original bytes (append to upstream)
// or answer locally (append to replies). Sets closing_ when the session must end.
void Session::handle_request(const std::string& frame,std::string& upstream,std::string& replies){
    const auto started=Clock::now();  // latency starts once the frame is complete
    ParsedMessage request;
    try {request=codec().parse(frame.substr(2));}
    catch(const ParseError& error){
        // MTI/STAN/RRN unknown: do not forward, do not save a row, do not invent a response.
        log(std::string("event=unparseable_request reason=")+error.what()+" closing session");
        closing_=true;return;
    }
    Decision decision{true,"not_checked",""};  // 0220/0420/0800...: unchanged Day 4 behavior
    if(request.mti=="0100"||request.mti=="0200"){
        // The reply needs STAN and RRN so the client can match it; without them we cannot answer.
        if(!request.present[11]||!request.present[37]){log("event=missing_stan_or_rrn closing session");closing_=true;return;}
        Database* db=database_.get();
        decision=evaluate(request,[db](const std::string& id){return lookup_merchant(db,id);});
    }
    if(decision.allowed){
        try{record_transaction(request,"request");}  // PENDING, as on Day 4
        catch(const std::exception& error){log(std::string("Database persistence failed: ")+error.what());}
        wait_for_response(request,started);
        upstream+=frame;  // the original frame, byte for byte
        log("event=forwarded mti="+request.mti);
        return;
    }
    try{replies+=local_reply(request,decision.response);}
    catch(const std::exception& error){log(std::string("event=local_reply_failed reason=")+error.what());closing_=true;return;}
    log("event=local_decline reason="+decision.reason+" mti="+request.mti+" de39="+decision.response+" elapsed_ms="+elapsed_ms(started));
    try{record_transaction(request,"request",decision.response);}  // DECLINED, never PENDING
    catch(const std::exception& error){log(std::string("Database persistence failed: ")+error.what());}
}

// Writes the local replies, then the forwarded frames, and only then reads more
// from the client, so input is paced by output (backpressure, as on Day 4).
void Session::send_batch(std::string upstream,std::string replies){
    auto self=shared_from_this();
    auto forward_then_continue=[self,upstream=std::move(upstream)]{
        auto next=[self]{if(self->closing_)self->stop();else if(!self->stopped_)self->read_client();};
        if(upstream.empty()){next();return;}
        auto bytes=std::make_shared<std::string>(upstream);
        asio::async_write(self->authorizer_,asio::buffer(*bytes),[self,bytes,next](const boost::system::error_code& error,std::size_t){
            if(error)self->stop();else next();
        });
    };
    if(replies.empty())forward_then_continue();
    else send_to_client(std::move(replies),forward_then_continue);
}

// Local replies and relayed responses share the client socket, so writes are
// queued and done one at a time (two overlapping async_writes could interleave).
void Session::send_to_client(std::string bytes,std::function<void()> done){
    client_writes_.push_back({std::move(bytes),std::move(done)});
    if(client_writes_.size()==1)write_client_front();  // otherwise a write is already running
}
void Session::write_client_front(){
    auto self=shared_from_this();
    asio::async_write(client_,asio::buffer(client_writes_.front().bytes),[self](const boost::system::error_code& error,std::size_t){
        if(error){self->stop();return;}
        if(self->stopped_)return;
        auto done=std::move(self->client_writes_.front().done);
        self->client_writes_.pop_front();
        if(!self->client_writes_.empty())self->write_client_front();
        else if(self->authorizer_eof_)self->half_close(self->client_);
        if(done)done();
        self->finish_if_done();
    });
}

// Bounded wait for the authorizer's answer. A timeout is not an approval and not
// proof that nothing happened: the row stays PENDING and the session is closed.
void Session::wait_for_response(const ParsedMessage& request,Clock::time_point started){
    if(!request.present[11]||!request.present[37])return;  // cannot be matched to a response
    const std::string key=request.fields[11]+request.fields[37];
    if(const auto old=in_flight_.find(key);old!=in_flight_.end())old->second.timer->cancel();
    auto timer=std::make_shared<asio::steady_timer>(client_.get_executor(),upstream_timeout_);
    in_flight_[key]=InFlight{started,timer};
    auto self=shared_from_this();
    timer->async_wait([self,key](const boost::system::error_code& error){
        if(error||self->stopped_||!self->in_flight_.count(key))return;  // cancelled or answered
        log("event=upstream_timeout elapsed_ms="+elapsed_ms(self->in_flight_[key].started)+
            " outcome=unknown record=PENDING closing session");
        self->stop();
    });
}
void Session::read_authorizer() {
    auto self=shared_from_this();
    authorizer_.async_read_some(asio::buffer(to_client_),[self](const boost::system::error_code& error,std::size_t bytes){
        if(self->stopped_)return;
        if(error==asio::error::eof){
            self->authorizer_eof_=true;
            if(self->client_writes_.empty())self->half_close(self->client_);  // else once the queue drains
            self->finish_if_done();}
        else if(error){self->stop();}
        else {
            Finished finished;
            self->observe_frames(self->pending_responses_,self->to_client_.data(),bytes,finished);
            // Relay unchanged (Day 4); read again only after this write (backpressure).
            self->send_to_client(std::string(self->to_client_.data(),bytes),[self,finished]{
                // Forwarded round trip ends when the response has been sent back to the client.
                for(const auto& [label,started]:finished)
                    log("event=forwarded_response "+label+" elapsed_ms="+elapsed_ms(started));
                if(!self->stopped_)self->read_authorizer();
            });
        }
    });
}
void Session::half_close(tcp::socket& socket) {
    boost::system::error_code ignored;
    socket.shutdown(tcp::socket::shutdown_send,ignored);
}
void Session::finish_if_done(){if(client_eof_ && authorizer_eof_ && client_writes_.empty())stop();}
void Session::stop(){
    if(stopped_)return;
    stopped_=true;
    for(auto& entry:in_flight_)entry.second.timer->cancel();  // timers must not outlive the session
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