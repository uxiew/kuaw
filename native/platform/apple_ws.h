// macOS 和 iOS 的 WebSocket：系统自带的 NSURLSessionWebSocketTask，代理、证书、掩码、分片都归系统管。实现 kuaw_ws_cmd，事件格式和 core/ws.c 一样。
// 只被 mac.m 和 ios.m 包含。事件回调都在 ws_queue 上，一条接一条，所以同一条连接的消息不会乱序。
#pragma once
#import <Foundation/Foundation.h>
#include "kuaw.h"

@interface KWs : NSObject <NSURLSessionWebSocketDelegate>
@end
static NSMutableDictionary<NSNumber *, KWs *> *ws_all; // 只在 ws_queue 上碰
static NSOperationQueue *ws_queue;

@implementation KWs {
@public
  uint32_t _id;
  NSURLSession *_session;
  NSURLSessionWebSocketTask *_task;
  BOOL _open, _over, _bye, _asked; // _bye：收到了对方的关闭帧；_asked：我们要过子协议
  NSInteger _code;
  NSString *_why;
}
- (void)emit:(uint32_t)ev text:(NSString *)s {
  const char *u = s.UTF8String ?: "";
  host_emit(EV_WS, _id, ev, u, (uint32_t)[s lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
}
- (void)finish:(NSString *)why { // 只算第一次。收到关闭帧之后，“收”和“任务结束”两边都会再报一次错
  if (_over) return;
  _over = YES;
  if (_bye) [self emit:WSEV_CLOSE text:[NSString stringWithFormat:@"%ld\t1\t%@", (long)_code, _why ?: @""]];
  else [self emit:WSEV_CLOSE text:[NSString stringWithFormat:@"1006\t0\t%@", why.length ? why : @"连接断开了"]];
  [_task cancel];
  [_session finishTasksAndInvalidate]; // 会话攥着自己不放，不作废就漏了
  [ws_all removeObjectForKey:@(_id)];
}
- (NSString *)explain:(NSError *)e {
  NSInteger st = [_task.response isKindOfClass:NSHTTPURLResponse.class] ? ((NSHTTPURLResponse *)_task.response).statusCode : 0;
  if (!_open && st == 101) return @"服务端的握手回应系统不接受。已知一种：Connection 头里带了多个值（比如 keep-alive, Upgrade），标准允许，但苹果的实现会拒绝，要在服务端或中间的代理上改成只有 Upgrade";
  if (!_open && st) return [NSString stringWithFormat:@"服务端没有升级成 WebSocket，回的是 HTTP %ld", (long)st];
  return e.localizedDescription;
}
- (void)next {
  __weak KWs *me = self;
  [_task receiveMessageWithCompletionHandler:^(NSURLSessionWebSocketMessage *m, NSError *e) {
    [ws_queue addOperationWithBlock:^{
      KWs *s = me;
      if (!s || s->_over) return;
      if (!m) { // 断了。关闭码由另一个回调送来，可能比这里晚一点，等它一下
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ [ws_queue addOperationWithBlock:^{ [s finish:[s explain:e]]; }]; });
        return;
      }
      if (m.type == NSURLSessionWebSocketMessageTypeString) [s emit:WSEV_TEXT text:m.string];
      else {
        NSData *b = [m.data base64EncodedDataWithOptions:0];
        host_emit(EV_WS, s->_id, WSEV_BIN, b.bytes, (uint32_t)b.length);
      }
      [s next];
    }];
  }];
}
- (void)URLSession:(NSURLSession *)s webSocketTask:(NSURLSessionWebSocketTask *)t didOpenWithProtocol:(NSString *)proto {
  if (_over) return;
  if (_asked && !proto.length) { // 系统放行，浏览器和 Node 都当失败，跟它们一致
    [self finish:@"服务端没有选我们要的子协议"];
    return;
  }
  _open = YES;
  [self emit:WSEV_OPEN text:proto ?: @""];
  [self next];
}
- (void)URLSession:(NSURLSession *)s webSocketTask:(NSURLSessionWebSocketTask *)t didCloseWithCode:(NSURLSessionWebSocketCloseCode)code reason:(NSData *)reason {
  _bye = YES;
  _code = code ?: 1005;
  _why = reason ? [[NSString alloc] initWithData:reason encoding:NSUTF8StringEncoding] : nil;
  [self finish:nil];
}
- (void)URLSession:(NSURLSession *)s task:(NSURLSessionTask *)t didCompleteWithError:(NSError *)e { [self finish:[self explain:e]]; }
@end

void kuaw_ws_cmd(uint32_t id, uint32_t arg, const char *s, uint32_t len) {
  if (!ws_queue) {
    ws_all = [NSMutableDictionary new];
    ws_queue = [NSOperationQueue new];
    ws_queue.maxConcurrentOperationCount = 1;
  }
  NSString *p = [[NSString alloc] initWithBytes:s ?: "" length:len encoding:NSUTF8StringEncoding] ?: @"";
  uint32_t op = arg & 255u;
  [ws_queue addOperationWithBlock:^{
    if (op == WS_OPEN) {
      KWs *w = [KWs new];
      w->_id = id;
      ws_all[@(id)] = w;
      NSArray<NSString *> *ls = [p componentsSeparatedByString:@"\n"];
      NSURL *u = [NSURL URLWithString:ls[0]];
      if (!u.host.length) {
        [w finish:@"网址不对，要以 ws:// 或 wss:// 开头"];
        return;
      }
      NSMutableURLRequest *r = [NSMutableURLRequest requestWithURL:u];
      r.timeoutInterval = 86400 * 365; // 这个时限在连上之后还算数，超过这么久没消息系统就断开；连接的时限下面自己掐
      w->_asked = ls.count > 1 && ls[1].length;
      if (w->_asked) [r setValue:ls[1] forHTTPHeaderField:@"Sec-WebSocket-Protocol"];
      for (NSUInteger i = 2; i < ls.count; i++) {
        NSRange c = [ls[i] rangeOfString:@":"];
        if (!c.length) continue;
        NSString *k = [ls[i] substringToIndex:c.location].lowercaseString;
        if ([@[ @"host", @"upgrade", @"connection", @"content-length", @"transfer-encoding" ] containsObject:k] || [k hasPrefix:@"sec-websocket-"]) continue; // 握手自己要用的，业务不能改
        [r setValue:[[ls[i] substringFromIndex:c.location + 1] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet] forHTTPHeaderField:k];
      }
      w->_session = [NSURLSession sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration delegate:w delegateQueue:ws_queue];
      w->_task = [w->_session webSocketTaskWithRequest:r];
      w->_task.maximumMessageSize = 32 << 20; // 默认只有 1 MB，超过就断开
      [w->_task resume];
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ [ws_queue addOperationWithBlock:^{ if (!w->_open) [w finish:@"服务端一直没有回应握手"]; }]; });
      return;
    }
    KWs *w = ws_all[@(id)];
    if (!w) return;
    if (op == WS_CLOSE) {
      if (!w->_open) {
        [w finish:@"还没连上就关了"];
        return;
      }
      uint32_t code = arg >> 16;
      [w->_task cancelWithCloseCode:(NSURLSessionWebSocketCloseCode)(code ?: 1005) reason:p.length ? [p dataUsingEncoding:NSUTF8StringEncoding] : nil];
      dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ [ws_queue addOperationWithBlock:^{ [w finish:@"对方没有回应关闭"]; }]; });
      return;
    }
    NSData *raw = op == WS_BIN ? [[NSData alloc] initWithBase64EncodedString:p options:0] : nil;
    NSURLSessionWebSocketMessage *m = raw ? [[NSURLSessionWebSocketMessage alloc] initWithData:raw] : [[NSURLSessionWebSocketMessage alloc] initWithString:p];
    NSUInteger n = raw ? raw.length : [p lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    [w->_task sendMessage:m completionHandler:^(NSError *e) {
      [ws_queue addOperationWithBlock:^{ if (!e && !w->_over) [w emit:WSEV_SENT text:@(n).stringValue]; }];
    }];
  }];
}
