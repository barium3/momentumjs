// Runs one sketch analysis per process. WebKit owns a separate content process.
#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>

// The page can request only job-specific names. Never convert a request URL
// into a filesystem path supplied by JavaScript.
@interface AnalysisFiles : NSObject <WKURLSchemeHandler>
@property(nonatomic, strong) NSDictionary<NSString *, NSDictionary *> *files;
@property(nonatomic, strong) NSMutableSet<id<WKURLSchemeTask>> *pending;
@end

@implementation AnalysisFiles
- (void)webView:(WKWebView *)view startURLSchemeTask:(id<WKURLSchemeTask>)task {
  NSURL *url = task.request.URL;
  NSDictionary *asset = self.files[url.absoluteString];
  if (!asset || ![task.request.HTTPMethod isEqualToString:@"GET"]) {
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorNoPermissionsToReadFile userInfo:nil]];
    return;
  }
  [self.pending addObject:task];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSError *error = nil;
    NSData *data = [NSData dataWithContentsOfFile:asset[@"path"] options:NSDataReadingMappedIfSafe error:&error];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (![self.pending containsObject:task]) return;
      [self.pending removeObject:task];
      if (!data) { [task didFailWithError:error]; return; }
      NSHTTPURLResponse *response = [[NSHTTPURLResponse alloc] initWithURL:url statusCode:200 HTTPVersion:@"HTTP/1.1"
          headerFields:@{@"Content-Type":asset[@"type"], @"Access-Control-Allow-Origin":@"*",
                         @"Content-Length":[@(data.length) stringValue]}];
      [task didReceiveResponse:response];
      [task didReceiveData:data];
      [task didFinish];
    });
  });
}
- (void)webView:(WKWebView *)view stopURLSchemeTask:(id<WKURLSchemeTask>)task {
  [self.pending removeObject:task];
}
@end

@interface AnalysisJob : NSObject <WKNavigationDelegate>
@property(nonatomic, strong) WKWebView *webView;
@property(nonatomic, copy) NSDictionary *request;
@property(nonatomic, strong) NSURL *pageURL;
@property(nonatomic, copy) NSString *resultPath;
@property(nonatomic) int status;
@property(nonatomic) BOOL finished;
@property(nonatomic, strong) NSTimer *watchdog;
@end

@implementation AnalysisJob
- (void)finish:(NSString *)response {
  if (self.finished) return;
  self.finished = YES;
  [self.watchdog invalidate];
  self.watchdog = nil;
  if (!response) response = @"{\"error\":\"The analysis runtime exited unexpectedly.\"}";
  self.status = [response writeToFile:self.resultPath atomically:YES
                           encoding:NSUTF8StringEncoding error:nil] ? 0 : 1;
  [NSApp stop:nil];
  // stop: takes effect after the next AppKit event. A hidden CLI window may
  // otherwise have no event to wake it after an asynchronous WebKit callback.
  [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
    location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
    subtype:0 data1:0 data2:0] atStart:YES];
}
- (void)webView:(WKWebView *)view decidePolicyForNavigationAction:(WKNavigationAction *)action
      decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
  BOOL localPage = action.targetFrame.isMainFrame && [action.request.URL isEqual:self.pageURL];
  decisionHandler(localPage ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webView:(WKWebView *)view didFinishNavigation:(WKNavigation *)navigation {
  [view callAsyncJavaScript:@"return await window.runAnalysis(job)"
                  arguments:@{@"job":self.request}
                    inFrame:nil inContentWorld:WKContentWorld.pageWorld
          completionHandler:^(id result, NSError *error) {
    [self finish:[result isKindOfClass:NSString.class] ? result : nil];
  }];
}
- (void)webView:(WKWebView *)view didFailProvisionalNavigation:(WKNavigation *)navigation
      withError:(NSError *)error { [self finish:nil]; }
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)view { [self finish:nil]; }
@end

int main(int argc, const char *argv[]) {
  @autoreleasepool {
    if (argc != 3) return 2;
    NSString *root = [NSString stringWithUTF8String:argv[1]];
    NSString *path = [NSString stringWithUTF8String:argv[2]];
    NSData *input = [NSData dataWithContentsOfFile:path];
    if (!input) return 2;
    NSDictionary *job = [NSJSONSerialization JSONObjectWithData:input options:0 error:nil];
    if (![job isKindOfClass:NSDictionary.class]) return 2;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    AnalysisJob *delegate = [AnalysisJob new];
    delegate.request = job;
    delegate.resultPath = [path stringByAppendingString:@".result"];
    WKWebViewConfiguration *config = [WKWebViewConfiguration new];
    config.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    AnalysisFiles *handler = [AnalysisFiles new];
    handler.pending = [NSMutableSet set];
    NSMutableDictionary *files = [NSMutableDictionary dictionary];
    for (NSDictionary *asset in job[@"files"][@"external"]) {
      NSString *name = asset[@"name"];
      if ([name isKindOfClass:NSString.class] && [asset[@"path"] isAbsolutePath] &&
          [asset[@"type"] isKindOfClass:NSString.class]) {
        files[ [@"momentum-asset://files/" stringByAppendingString:name] ] = asset;
      }
    }
    handler.files = files;
    [config setURLSchemeHandler:handler forURLScheme:@"momentum-asset"];
    // p5's loaders use XMLHttpRequest for local sketch data.
    [config.preferences setValue:@YES forKey:@"allowFileAccessFromFileURLs"];
    delegate.webView = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 100, 100)
                                          configuration:config];
    delegate.webView.navigationDelegate = delegate;
    NSURL *rootURL = [NSURL fileURLWithPath:root isDirectory:YES];
    delegate.pageURL = [rootURL URLByAppendingPathComponent:@"js/analysis-host/index.html"];
    [delegate.webView loadFileURL:delegate.pageURL
          allowingReadAccessToURL:rootURL];
    delegate.watchdog = [NSTimer scheduledTimerWithTimeInterval:15 repeats:NO block:^(NSTimer *timer) {
      [delegate finish:@"{\"error\":\"Sketch analysis timed out.\"}"];
    }];
    [NSApp run];
    return delegate.status;
  }
}
