#if defined(__APPLE__)

#include "https_client.hpp"

#include <chrono>
#include <condition_variable>
#include <mutex>

#import <Foundation/Foundation.h>

namespace {

// What the session's own queue shares with the caller, who may leave first
struct Shared {
    std::mutex mu;
    std::condition_variable cv;
    std::string fresh;   // arrived, not handed on yet
    cppdesk::ai::HttpResult head;
    bool done = false;
    cppdesk::ai::NetError error = cppdesk::ai::NetError::None;
    ~Shared() { cppdesk::ai::detail::wipeText(fresh); }
};

} // namespace

@interface CppDeskAiDelegate : NSObject <NSURLSessionDataDelegate> {
@public
    std::shared_ptr<Shared> shared;
}
@end

@implementation CppDeskAiDelegate

- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request completionHandler:(void (^)(NSURLRequest*))completionHandler {
    completionHandler(nil);   // never: the answer is the redirect itself
}

// The certificate is looked at as always; nobody is signed in by a stored name or ticket, so the answer is the 401 itself
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didReceiveChallenge:(NSURLAuthenticationChallenge*)challenge
 completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential*))completionHandler {
    const bool certificate = [challenge.protectionSpace.authenticationMethod isEqualToString:NSURLAuthenticationMethodServerTrust];
    completionHandler(certificate ? NSURLSessionAuthChallengePerformDefaultHandling : NSURLSessionAuthChallengeRejectProtectionSpace, nil);
}

- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveResponse:(NSURLResponse*)response
 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
    if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
        NSHTTPURLResponse* http = (NSHTTPURLResponse*)response;
        std::lock_guard<std::mutex> lk(shared->mu);
        shared->head.status = static_cast<int>(http.statusCode);
        for (NSString* name in http.allHeaderFields) {
            NSString* line = [NSString stringWithFormat:@"%@: %@", name, http.allHeaderFields[name]];
            if (line.UTF8String) cppdesk::ai::detail::addHeaderLine(line.UTF8String, shared->head);
        }
        shared->cv.notify_all();
    }
    completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveData:(NSData*)data {
    std::lock_guard<std::mutex> lk(shared->mu);
    if (shared->fresh.size() > cppdesk::ai::kMaxAnswerBytes) return;   // already too much
    cppdesk::ai::detail::addWiped(shared->fresh, { static_cast<const char*>(data.bytes), data.length });
    shared->cv.notify_all();
}

- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
    using cppdesk::ai::NetError;
    NetError kind = NetError::None;
    if (error) {
        switch (error.code) {
            case NSURLErrorTimedOut: kind = NetError::TimedOut; break;
            case NSURLErrorSecureConnectionFailed:
            case NSURLErrorServerCertificateHasBadDate:
            case NSURLErrorServerCertificateUntrusted:
            case NSURLErrorServerCertificateHasUnknownRoot:
            case NSURLErrorServerCertificateNotYetValid: kind = NetError::Certificate; break;
            default: kind = NetError::NoNetwork;
        }
    }
    std::lock_guard<std::mutex> lk(shared->mu);
    shared->error = kind;
    shared->done = true;
    shared->cv.notify_all();
}

@end

namespace cppdesk::ai {

namespace {

NSString* text(std::string_view s) {
    return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
}

class SessionClient : public HttpsClient {
public:
    HttpResult send(const HttpRequest& r, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop) override {
        HttpResult out;
        if (!detail::wellFormed(r)) { out.error = NetError::BadRequest; return out; }
        if (stop) { out.error = NetError::Stopped; return out; }
        const detail::Endpoint to = detail::endpointFor(r.host);
        if (to.port == 0) { out.error = NetError::NoNetwork; return out; }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(r.maxSeconds);
        @autoreleasepool {
            NSURLSessionConfiguration* config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
            config.HTTPCookieStorage = nil;
            config.HTTPShouldSetCookies = NO;
            config.URLCredentialStorage = nil;
            config.URLCache = nil;
            config.timeoutIntervalForRequest = r.maxSeconds;
            config.timeoutIntervalForResource = r.maxSeconds;

            NSURL* url = [NSURL URLWithString:text((to.secure ? "https://" : "http://") + to.host + ":" + std::to_string(to.port) + r.path)];
            if (!url) { out.error = NetError::BadRequest; return out; }
            NSMutableURLRequest* request = [NSMutableURLRequest requestWithURL:url];
            request.HTTPMethod = text(r.method);
            [request setValue:@"CppDesk" forHTTPHeaderField:@"User-Agent"];
            for (const auto& [name, value] : r.headers) [request setValue:text(value) forHTTPHeaderField:text(name)];
            // The system's copy of the key cannot be wiped; it goes with the request
            if (r.bearer) [request setValue:[@"Bearer " stringByAppendingString:text(r.bearer->view())] forHTTPHeaderField:@"Authorization"];
            if (!r.body.empty()) request.HTTPBody = [NSData dataWithBytes:r.body.data() length:r.body.size()];

            auto shared = std::make_shared<Shared>();
            CppDeskAiDelegate* delegate = [[CppDeskAiDelegate alloc] init];
            delegate->shared = shared;
            NSURLSession* session = [NSURLSession sessionWithConfiguration:config delegate:delegate delegateQueue:nil];
            [[session dataTaskWithRequest:request] resume];

            size_t total = 0;
            for (;;) {
                NetError error = NetError::None;
                std::string piece;
                bool done = false;
                {
                    std::unique_lock<std::mutex> lk(shared->mu);
                    if (!shared->done && shared->fresh.empty()) shared->cv.wait_for(lk, std::chrono::milliseconds(50));
                    piece.swap(shared->fresh);
                    done = shared->done;
                    error = shared->error;
                    out.status = shared->head.status;
                    out.headers = shared->head.headers;
                }
                const NetError passed = detail::passOn(piece, out.status, total, onBody, stop);
                detail::wipeText(piece);
                if (passed != NetError::None) error = passed;
                else if (!done && std::chrono::steady_clock::now() >= deadline) error = NetError::TimedOut;
                else if (!done) continue;
                out.error = error;
                break;
            }
            [session invalidateAndCancel];   // also lets go of the delegate
        }
        return out;
    }
};

} // namespace

std::unique_ptr<HttpsClient> systemHttpsClient() { return std::make_unique<SessionClient>(); }

} // namespace cppdesk::ai

#endif
