/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_game_art.h"

#import <ImageIO/ImageIO.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "xenia/app/game_title_db.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

namespace {

// Longest side, in pixels, of a cover stored on disk. Anything larger is
// downsampled before it is written.
constexpr CGFloat kMaxStoredArtPixels = 1024.0;
// Covers not in the library and untouched for this long are pruned.
constexpr NSTimeInterval kArtPruneAge = 30.0 * 24.0 * 3600.0;
// How long a title none of the art sources has an image for waits before
// asking again.
constexpr NSTimeInterval kArtMissingRetryAge = 7.0 * 24.0 * 3600.0;

NSString* xe_art_cache_dir_named(NSString* name) {
  NSString* caches = @(xe_get_ios_caches_path().c_str());
  NSString* dir = [caches stringByAppendingPathComponent:name];
  [[NSFileManager defaultManager] createDirectoryAtPath:dir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
  return dir;
}

// The directory statics are first touched from the main thread and from the
// NSURLSession and image queues, so they initialise through dispatch_once.
NSString* xe_game_art_cache_dir(void) {
  static NSString* dir;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    // Covers from edge's sources. "game-art" held another repository's.
    dir = [xe_art_cache_dir_named(@"game-boxart") retain];  // MRC
    NSString* old_dir = [dir.stringByDeletingLastPathComponent
        stringByAppendingPathComponent:@"game-art"];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      [[NSFileManager defaultManager] removeItemAtPath:old_dir error:nil];
    });
  });
  return dir;
}

NSString* xe_game_background_cache_dir(void) {
  static NSString* dir;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    dir = [xe_art_cache_dir_named(@"game-background-art") retain];
  });
  return dir;
}

NSString* xe_game_art_hex(uint32_t title_id) { return XEFormatTitleIDHexLower(title_id); }

NSString* xe_art_path(NSString* dir, uint32_t title_id) {
  return [dir stringByAppendingPathComponent:[xe_game_art_hex(title_id)
                                                 stringByAppendingString:@".jpg"]];
}

// Pre-decoded, downsampled covers keyed by title id. Filled off the main
// thread; NSCache evicts under pressure and the memory warning observer
// below empties it outright.
NSCache<NSNumber*, UIImage*>* xe_art_thumbnail_cache(void) {
  static NSCache<NSNumber*, UIImage*>* cache;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    cache = [[NSCache alloc] init];
    cache.name = @"xenia.game-art.thumbnails";
    cache.countLimit = 160;
    [[NSNotificationCenter defaultCenter]
        addObserverForName:UIApplicationDidReceiveMemoryWarningNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification* __unused note) {
                  [cache removeAllObjects];
                }];
  });
  return cache;
}

dispatch_queue_t xe_art_decode_queue(void) {
  static dispatch_queue_t queue;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_CONCURRENT, QOS_CLASS_USER_INITIATED, 0);
    queue = dispatch_queue_create("xenia.game-art.decode", attr);
  });
  return queue;
}

// Reads and decodes `source` at no more than `max_pixels` on the longest side.
// The bitmap is decoded immediately so the first draw on the main thread does
// not pay for it.
UIImage* xe_art_decode_thumbnail(CGImageSourceRef source, CGFloat max_pixels) {
  if (!source || CGImageSourceGetCount(source) == 0) {
    return nil;
  }
  NSDictionary* options = @{
    (id)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
    (id)kCGImageSourceCreateThumbnailWithTransform : @YES,
    (id)kCGImageSourceShouldCacheImmediately : @YES,
    (id)kCGImageSourceThumbnailMaxPixelSize : @(max_pixels),
  };
  CGImageRef cg = CGImageSourceCreateThumbnailAtIndex(source, 0, (CFDictionaryRef)options);
  if (!cg) {
    return nil;
  }
  UIImage* image = [UIImage imageWithCGImage:cg scale:1.0 orientation:UIImageOrientationUp];
  CGImageRelease(cg);
  return image;
}

// |image| scaled up to |max_pixels| on its longest side, with Core Graphics' high-quality
// resampling, when it is smaller. Box art is 219x300 pixels and a Mac's library tile draws it at
// about 400x550: scaled once here it keeps its edges, where the GPU's bilinear scaling at draw
// time left it soft. Returns |image| when it is large enough or can't be scaled.
UIImage* xe_art_scale_up(UIImage* image, CGFloat max_pixels) {
  CGImageRef cg = image.CGImage;
  if (!cg) {
    return image;
  }
  const CGFloat width = CGImageGetWidth(cg);
  const CGFloat height = CGImageGetHeight(cg);
  const CGFloat longest = MAX(width, height);
  if (longest <= 0.0 || longest >= max_pixels) {
    return image;
  }
  const CGFloat factor = max_pixels / longest;
  const size_t out_width = static_cast<size_t>(lround(width * factor));
  const size_t out_height = static_cast<size_t>(lround(height * factor));
  CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef context = CGBitmapContextCreate(nullptr, out_width, out_height, 8, 0, space,
                                               static_cast<uint32_t>(kCGImageAlphaNoneSkipLast) |
                                                   static_cast<uint32_t>(kCGBitmapByteOrder32Big));
  CGColorSpaceRelease(space);
  if (!context) {
    return image;
  }
  CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
  CGContextDrawImage(context, CGRectMake(0.0, 0.0, out_width, out_height), cg);
  CGImageRef scaled = CGBitmapContextCreateImage(context);
  CGContextRelease(context);
  if (!scaled) {
    return image;
  }
  UIImage* result = [UIImage imageWithCGImage:scaled scale:1.0 orientation:UIImageOrientationUp];
  CGImageRelease(scaled);
  return result;
}

// Reads the pixel size from the header only.
bool xe_art_header_size(CGImageSourceRef source, CGSize* size_out) {
  if (!source || CGImageSourceGetCount(source) == 0 ||
      CGImageSourceGetStatus(source) != kCGImageStatusComplete) {
    return false;
  }
  NSDictionary* props =
      CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source, 0, nullptr));
  NSNumber* w = props[(id)kCGImagePropertyPixelWidth];
  NSNumber* h = props[(id)kCGImagePropertyPixelHeight];
  if (w.doubleValue <= 0 || h.doubleValue <= 0) {
    return false;
  }
  *size_out = CGSizeMake(w.doubleValue, h.doubleValue);
  return true;
}

// Validates downloaded bytes with an ImageIO header check (no full decode),
// downsamples oversized art, and writes the result to `path`. Returns the
// decoded image, or nil when the bytes are not an image.
UIImage* xe_art_store_download(NSData* data, NSString* path) {
  CGImageSourceRef source = CGImageSourceCreateWithData((CFDataRef)data, nullptr);
  if (!source) {
    return nil;
  }
  CGSize size = CGSizeZero;
  UIImage* image = nil;
  if (xe_art_header_size(source, &size)) {
    if (MAX(size.width, size.height) > kMaxStoredArtPixels) {
      image = xe_art_decode_thumbnail(source, kMaxStoredArtPixels);
      if (image) {
        NSMutableData* jpeg = [NSMutableData data];
        CGImageDestinationRef dest = CGImageDestinationCreateWithData(
            (CFMutableDataRef)jpeg, (CFStringRef)UTTypeJPEG.identifier, 1, nullptr);
        if (dest) {
          CGImageDestinationAddImage(
              dest, image.CGImage,
              (CFDictionaryRef) @{(id)kCGImageDestinationLossyCompressionQuality : @0.85});
          if (CGImageDestinationFinalize(dest)) {
            [jpeg writeToFile:path atomically:YES];
          }
          CFRelease(dest);
        }
      }
    } else {
      image = xe_art_decode_thumbnail(source, kMaxStoredArtPixels);
      if (image) {
        [data writeToFile:path atomically:YES];
      }
    }
  }
  CFRelease(source);
  return image;
}

// Fetch bookkeeping. Everything below is touched on the main thread only.
// Keys are "cover:<hex>" / "background:<hex>" so the two fetchers share one
// throttle without colliding.
NSMutableDictionary<NSString*, NSMutableArray*>* xe_art_waiters(void) {
  static NSMutableDictionary* waiters;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    waiters = [[NSMutableDictionary alloc] init];
  });
  return waiters;
}

NSMutableDictionary<NSString*, NSDate*>* xe_art_retry_after(void) {
  static NSMutableDictionary* retry_after;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    retry_after = [[NSMutableDictionary alloc] init];
  });
  return retry_after;
}

// Dropped connections in a row, per key, for the backoff below.
NSMutableDictionary<NSString*, NSNumber*>* xe_art_failures(void) {
  static NSMutableDictionary* failures;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    failures = [[NSMutableDictionary alloc] init];
  });
  return failures;
}

void xe_art_call_all(NSArray* completions, UIImage* image) {
  for (void (^completion)(UIImage*) in completions) {
    completion(image);
  }
}

// Shared cover/background fetcher. Duplicate requests for a key that is in
// flight, or recently failed, are folded into the same waiter list and every
// completion is invoked exactly once on the main thread (nil on failure).
// Tries |urls| in order, as edge's DownloadCoverArt does, and calls back with
// the first image. A title is remembered as missing when every URL is a 404.
void xe_fetch_art_from(NSArray<NSURL*>* urls, NSUInteger index, bool all_missing,
                       NSString* path, NSString* missing_path,
                       void (^done)(UIImage* _Nullable image, bool is_http)) {
  if (index >= urls.count) {
    if (all_missing) {
      [[NSData data] writeToFile:missing_path atomically:YES];
    }
    done(nil, all_missing);
    return;
  }
  NSURLSessionDataTask* task = [[NSURLSession sharedSession]
        dataTaskWithURL:urls[index]
      completionHandler:^(NSData* data, NSURLResponse* response, NSError* error) {
        NSHTTPURLResponse* http = (NSHTTPURLResponse*)response;
        const bool is_http = !error && [http isKindOfClass:[NSHTTPURLResponse class]];
        if (is_http && http.statusCode == 200 && data.length > 0) {
          if (UIImage* image = xe_art_store_download(data, path)) {
            [[NSFileManager defaultManager] removeItemAtPath:missing_path error:nil];
            done(image, true);
            return;
          }
        }
        xe_fetch_art_from(urls, index + 1, all_missing && is_http && http.statusCode == 404,
                          path, missing_path, done);
      }];
  [task resume];
}

void xe_fetch_art(NSString* key, NSArray<NSURL*>* urls, NSString* dir, uint32_t title_id,
                  void (^completion)(UIImage* _Nullable image)) {
  if (![NSThread isMainThread]) {
    void (^copied)(UIImage*) = [completion copy];
    [urls retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      xe_fetch_art(key, urls, dir, title_id, copied);
      [urls release];
    });
    [copied release];
    return;
  }
  if (!urls.count) {
    if (completion) {
      completion(nil);
    }
    return;
  }
  NSMutableDictionary* waiters = xe_art_waiters();
  NSMutableArray* pending = waiters[key];
  if (pending) {
    if (completion) {
      [pending addObject:[[completion copy] autorelease]];
    }
    return;
  }
  NSDate* retry_after = xe_art_retry_after()[key];
  NSString* path = xe_art_path(dir, title_id);
  // The art sources have no image for some titles: 404s from all of them are
  // remembered on disk, so those aren't asked for again on every launch.
  NSString* missing_path = [path.stringByDeletingPathExtension
      stringByAppendingPathExtension:@"missing"];
  NSDate* missing_since = [[NSFileManager defaultManager] attributesOfItemAtPath:missing_path
                                                                           error:nil]
                              .fileModificationDate;
  if ((retry_after && [retry_after timeIntervalSinceNow] > 0) ||
      (missing_since && -[missing_since timeIntervalSinceNow] < kArtMissingRetryAge)) {
    if (completion) {
      completion(nil);
    }
    return;
  }
  pending = [NSMutableArray array];
  if (completion) {
    [pending addObject:[[completion copy] autorelease]];
  }
  waiters[key] = pending;

  xe_fetch_art_from(urls, 0, true, path, missing_path, ^(UIImage* image, bool is_http) {
    [image retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      NSArray* completions = [waiters[key] retain];
      [waiters removeObjectForKey:key];
      // A dropped or timed-out connection (cellular, a tunnel, many covers asked for at once) is
      // worth asking again soon, 5 s then doubling up to 5 min; servers that answered without the
      // image, much later.
      const NSUInteger failures = is_http ? 0 : [xe_art_failures()[key] unsignedIntegerValue] + 1;
      const NSTimeInterval retry_delay =
          is_http ? 300.0 : MIN(5.0 * double(1u << MIN(failures - 1, NSUInteger(6))), 300.0);
      if (image || is_http) {
        [xe_art_failures() removeObjectForKey:key];
      } else {
        xe_art_failures()[key] = @(failures);
      }
      if (image) {
        [xe_art_retry_after() removeObjectForKey:key];
        [xe_art_thumbnail_cache() removeObjectForKey:@(title_id)];
        if (dir == xe_game_art_cache_dir()) {
          [[NSNotificationCenter defaultCenter]
              postNotificationName:XeniaGameArtCoverDidArriveNotification
                            object:@(title_id)];
        }
      } else {
        // Throttle repeated failed downloads while still allowing
        // periodic retries.
        xe_art_retry_after()[key] = [NSDate dateWithTimeIntervalSinceNow:retry_delay];
      }
      xe_art_call_all(completions, image);
      [completions release];
      [image release];
    });
  });
}

}  // namespace

NSNotificationName const XeniaGameArtCoverDidArriveNotification =
    @"XeniaGameArtCoverDidArriveNotification";

UIImage* xe_cached_game_art(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  return [UIImage imageWithContentsOfFile:xe_art_path(xe_game_art_cache_dir(), title_id)];
}

NSString* xe_cached_game_art_path(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  NSString* path = xe_art_path(xe_game_art_cache_dir(), title_id);
  NSDictionary* attributes = [[NSFileManager defaultManager] attributesOfItemAtPath:path
                                                                              error:nil];
  return attributes.fileSize > 0 ? path : nil;
}

UIImage* xe_cached_game_background_art(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  return [UIImage imageWithContentsOfFile:xe_art_path(xe_game_background_cache_dir(), title_id)];
}

BOOL xe_has_cached_game_background_art(uint32_t title_id) {
  return title_id && [[NSFileManager defaultManager]
                         fileExistsAtPath:xe_art_path(xe_game_background_cache_dir(), title_id)];
}

UIImage* xe_cached_game_art_thumbnail(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  return [xe_art_thumbnail_cache() objectForKey:@(title_id)];
}

void xe_load_game_art_thumbnail(uint32_t title_id, CGFloat max_pixels,
                                void (^completion)(UIImage* _Nullable image)) {
  void (^copied)(UIImage*) = [completion copy];
  if (!title_id) {
    if (copied) {
      copied(nil);
    }
    [copied release];
    return;
  }
  NSString* path = xe_art_path(xe_game_art_cache_dir(), title_id);
  dispatch_async(xe_art_decode_queue(), ^{
    UIImage* image = nil;
    NSURL* file = [NSURL fileURLWithPath:path];
    CGImageSourceRef source = CGImageSourceCreateWithURL((CFURLRef)file, nullptr);
    if (source) {
      image = xe_art_decode_thumbnail(source, MAX(max_pixels, 64.0));
      CFRelease(source);
    }
    // ImageIO only scales down. A Mac's tiles are larger than the art (see xe_art_scale_up).
    if (image && xe_host_is_mac()) {
      image = xe_art_scale_up(image, max_pixels);
    }
    if (image) {
      [xe_art_thumbnail_cache() setObject:image forKey:@(title_id)];
      // Pruning goes by when a cover was last shown, not when it was downloaded.
      [[NSFileManager defaultManager] setAttributes:@{NSFileModificationDate : [NSDate date]}
                                       ofItemAtPath:path
                                              error:nil];
    }
    [image retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (copied) {
        copied(image);
      }
      [copied release];
      [image release];
    });
  });
}

void xe_purge_game_art_cache(void) { [xe_art_thumbnail_cache() removeAllObjects]; }

void xe_prune_game_art_cache(NSSet<NSNumber*>* keep_title_ids) {
  NSSet* keep = [keep_title_ids copy];
  dispatch_async(xe_art_decode_queue(), ^{
    NSFileManager* fm = [NSFileManager defaultManager];
    NSDate* cutoff = [NSDate dateWithTimeIntervalSinceNow:-kArtPruneAge];
    for (NSString* dir in @[ xe_game_art_cache_dir(), xe_game_background_cache_dir() ]) {
      for (NSString* name in [fm contentsOfDirectoryAtPath:dir error:nil]) {
        NSString* stem = name.stringByDeletingPathExtension;
        unsigned int value = 0;
        if (![[NSScanner scannerWithString:stem] scanHexInt:&value] ||
            [keep containsObject:@(value)]) {
          continue;
        }
        NSString* path = [dir stringByAppendingPathComponent:name];
        NSDate* modified = [fm attributesOfItemAtPath:path error:nil].fileModificationDate;
        if (modified && [modified compare:cutoff] == NSOrderedAscending) {
          [fm removeItemAtPath:path error:nil];
        }
      }
    }
    [keep release];
  });
}

void xe_fetch_game_art(uint32_t title_id, void (^completion)(UIImage* _Nullable image)) {
  if (!title_id || !xe_ios_online_features_enabled()) {
    if (completion) {
      completion(nil);
    }
    return;
  }
  // Edge's box art sources for the title, best first.
  NSMutableArray<NSURL*>* urls = [NSMutableArray array];
  for (const std::string& url : xe::app::GetBoxArtUrls(title_id)) {
    if (NSURL* ns_url = [NSURL URLWithString:@(url.c_str())]) {
      [urls addObject:ns_url];
    }
  }
  xe_fetch_art([@"cover:" stringByAppendingString:xe_game_art_hex(title_id)], urls,
               xe_game_art_cache_dir(), title_id, completion);
}

NSDate* xe_game_art_retry_date(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  NSString* key = [@"cover:" stringByAppendingString:xe_game_art_hex(title_id)];
  NSDate* date = xe_art_retry_after()[key];
  return [date timeIntervalSinceNow] > 0 ? date : nil;
}

void xe_fetch_game_background_art(uint32_t title_id, void (^completion)(UIImage* _Nullable image)) {
  if (!title_id || !xe_ios_online_features_enabled()) {
    if (completion) {
      completion(nil);
    }
    return;
  }
  NSString* url_str = [NSString stringWithFormat:@"https://raw.githubusercontent.com/xenia-manager/"
                                                 @"x360db/main/titles/%@/artwork/background.jpg",
                                                 XEFormatTitleIDHexUpper(title_id)];
  xe_fetch_art([@"background:" stringByAppendingString:xe_game_art_hex(title_id)],
               @[ [NSURL URLWithString:url_str] ], xe_game_background_cache_dir(), title_id,
               completion);
}
