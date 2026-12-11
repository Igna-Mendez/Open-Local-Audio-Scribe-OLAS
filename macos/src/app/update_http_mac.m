/* update_http_mac.m — HTTPS transport for the update check, macOS.
 *
 * Objective-C because NSURLSession is the only HTTPS client shipped with
 * macOS that needs no extra library; adding libcurl to a self-contained build
 * for one GET would be a poor trade.
 *
 * MUST BE COMPILED AS Objective-C: Core Foundation / Foundation headers use
 * block syntax, which no C compiler parses. See macos/Makefile.
 *
 * The completion-handler form is used with a semaphore so the caller keeps the
 * simple synchronous contract documented in update.h.
 */
#define _DARWIN_C_SOURCE 1

#include "update.h"
#include "util.h"

#import <Foundation/Foundation.h>

int olas_update_config_path(char *out, size_t cap) {
    if (!out || cap < 2) return 0;

    /* Same place the app keeps its other state: alongside the binary if that
     * is writable, else $HOME. Mirrors main_gtk.c's resolution so the update
     * dismissal lands in the config the options bar actually reads. */
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 0;

    const int n = snprintf(out, cap, "%s/Library/Application Support/olas2/olas2.conf", home);
    if (n <= 0 || (size_t)n >= cap) return 0;

    /* Make sure the directory exists; NSFileManager is easier than
     * mkdir -p by hand here. */
    NSString *dir = [[NSString stringWithUTF8String:out]
                        stringByDeletingLastPathComponent];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:NULL];
    return 1;
}

int olas_update_http_get_json(const char *host, const char *owner_repo,
                              char *body, size_t cap, int timeout_ms) {
    if (!host || !owner_repo || !body || cap == 0) return -1;
    body[0] = '\0';

    char url[512];
    const int n = snprintf(url, sizeof url,
                           "https://%s/repos/%s/releases/latest",
                           host, owner_repo);
    if (n <= 0 || (size_t)n >= sizeof url) return -1;

    NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
    if (!u) return -1;

    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:u];
    [req setHTTPMethod:@"GET"];
    /* GitHub rejects requests without a User-Agent. */
    [req setValue:@"olas2-update-check" forHTTPHeaderField:@"User-Agent"];
    [req setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];
    [req setTimeoutInterval:(timeout_ms > 0 ? timeout_ms / 1000.0 : 5.0)];

    __block int result = -1;
    __block NSData *payload = nil;
    __block NSInteger status = 0;

    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    NSURLSessionDataTask *task =
        [[NSURLSession sharedSession] dataTaskWithRequest:req
                                        completionHandler:
            ^(NSData *data, NSURLResponse *resp, NSError *err) {
                if (err) {
                    result = -1;
                } else {
                    status = [(NSHTTPURLResponse *)resp statusCode];
                    if (status == 200) {
                        payload = [data retain];
                        result = 0;
                    } else {
                        result = -2;
                    }
                }
                dispatch_semaphore_signal(done);
            }];
    [task resume];

    /* Bounded wait: never hang a worker thread on a dead network. */
    const int64_t wait_ns = (int64_t)(timeout_ms > 0 ? timeout_ms : 5000) * 1000000LL;
    if (dispatch_semaphore_wait(done,
            dispatch_time(DISPATCH_TIME_NOW, wait_ns)) != 0) {
        [task cancel];
        dispatch_release(done);
        return -1;
    }
    dispatch_release(done);

    if (result == 0 && payload) {
        const NSUInteger len = [payload length];
        const NSUInteger copy = (len < cap - 1) ? len : cap - 1;
        memcpy(body, [payload bytes], copy);
        body[copy] = '\0';
    }
    [payload release];
    return result;
}
