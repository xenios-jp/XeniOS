/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/gpu_lab/trace_viewer_ios.h"

#import <GameController/GameController.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

#include "xenia/base/cvar.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_theme.h"

DEFINE_string(trace_viewer_mode, "step",
              "Trace Bench viewer: \"step\" (paused, draw by draw) or "
              "\"full\" (every frame at full speed).",
              "Metal");
DEFINE_int32(trace_viewer_pass, -1,
             "Trace Bench viewer: in step mode, open at the end of this pass "
             "of the first frame. -1 opens at the end of the frame.",
             "Metal");

using xe::gpu::metal::TraceViewer;

namespace {

NSString* ToNS(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()]; }

const char* LoadName(TraceViewer::Load load) {
  switch (load) {
    case TraceViewer::Load::kLoad:
      return "load";
    case TraceViewer::Load::kClear:
      return "clear";
    case TraceViewer::Load::kDontCare:
      return "any";
    default:
      return "";
  }
}

const char* StoreName(TraceViewer::Store store) {
  switch (store) {
    case TraceViewer::Store::kStore:
      return "store";
    case TraceViewer::Store::kDontCare:
      return "discard";
    case TraceViewer::Store::kResolve:
      return "resolve";
    default:
      return "?";
  }
}

NSString* PassShape(const TraceViewer::Pass& pass) {
  NSMutableString* s = [NSMutableString stringWithFormat:@"%u×%u", pass.width, pass.height];
  if (pass.area_height && pass.area_height < pass.height) {
    [s appendFormat:@" (rows %u)", pass.area_height];
  }
  if (pass.samples > 1) {
    [s appendFormat:@" · %u× MSAA", pass.samples];
  }
  if (!pass.formats.empty()) {
    [s appendFormat:@" · %@", ToNS(pass.formats)];
  }
  return s;
}

NSString* PassActions(const TraceViewer::Pass& pass) {
  NSMutableString* s = [NSMutableString string];
  if (pass.color_count) {
    [s appendFormat:@"C %s → %s", LoadName(pass.color_load), StoreName(pass.color_store)];
  }
  if (pass.depth) {
    [s appendFormat:@"%@Z %s → %s", s.length ? @"   " : @"", LoadName(pass.depth_load),
                    StoreName(pass.depth_store)];
  }
  [s appendFormat:@"%@%u draw%s", s.length ? @"   " : @"", pass.draws, pass.draws == 1 ? "" : "s"];
  return s;
}

NSString* Milliseconds(double ms) {
  if (ms < 0.0) {
    return @"–";
  }
  return ms < 10.0 ? [NSString stringWithFormat:@"%.2f ms", ms]
                   : [NSString stringWithFormat:@"%.1f ms", ms];
}

// The attachment control's segments are the final image (GPU Lab only), then
// the targets 0 to 4.
int AttachmentOfSegment(NSInteger segment, bool has_final) {
  return !has_final ? int(segment) : segment == 0 ? 5 : int(segment) - 1;
}
NSInteger SegmentOfAttachment(int attachment, bool has_final) {
  return !has_final ? attachment : attachment == 5 ? 0 : attachment + 1;
}

UIColor* Amber() { return [XeniaTheme statusWarning]; }

UIFont* Mono(CGFloat size, UIFontWeight weight) {
  return [UIFont monospacedDigitSystemFontOfSize:size weight:weight];
}

UILabel* MakeLabel(CGFloat size, UIFontWeight weight, UIColor* color) {
  UILabel* label = [[[UILabel alloc] init] autorelease];
  label.font = [UIFont systemFontOfSize:size weight:weight];
  label.textColor = color;
  label.adjustsFontSizeToFitWidth = YES;
  label.minimumScaleFactor = 0.7;
  return label;
}

}  // namespace

// The frame's passes in a row, each as wide as its GPU time; touch or drag
// to pick one.
@interface XeniaTraceTimeline : UIControl
@property(nonatomic, readonly) int selectedPass;
- (void)setPasses:(const std::vector<TraceViewer::Pass>&)passes current:(int)current;
@end

@implementation XeniaTraceTimeline {
  std::vector<CGFloat> _edges;  // Fractions of the width, one more than passes.
  int _current;
}
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    self.backgroundColor = [UIColor clearColor];
    self.contentMode = UIViewContentModeRedraw;
    self.isAccessibilityElement = YES;
    self.accessibilityLabel = @"Passes";
    self.accessibilityTraits = UIAccessibilityTraitAdjustable;
    _current = -1;
    _selectedPass = -1;
  }
  return self;
}
- (void)setPasses:(const std::vector<TraceViewer::Pass>&)passes current:(int)current {
  double total = 0.0;
  for (const TraceViewer::Pass& pass : passes) {
    total += std::max(pass.gpu_ms, 0.0);
  }
  // Unmeasured passes, and the tiniest, still get a sliver.
  double floor = total > 0.0 ? total * 0.004 : 1.0;
  std::vector<CGFloat> edges(1, 0.0);
  double sum = 0.0;
  for (const TraceViewer::Pass& pass : passes) {
    sum += std::max(pass.gpu_ms, floor);
    edges.push_back(CGFloat(sum));
  }
  for (CGFloat& edge : edges) {
    edge = sum > 0.0 ? edge / CGFloat(sum) : 0.0;
  }
  if (edges != _edges || current != _current) {
    _edges = std::move(edges);
    _current = current;
    self.accessibilityValue =
        current >= 0 ? [NSString stringWithFormat:@"Pass %d of %zu", current + 1, passes.size()]
                     : nil;
    [self setNeedsDisplay];
  }
}
- (void)drawRect:(CGRect)rect {
  CGRect b = self.bounds;
  CGFloat w = b.size.width;
  for (size_t i = 0; i + 1 < _edges.size(); ++i) {
    CGFloat x0 = std::round(_edges[i] * w), x1 = std::round(_edges[i + 1] * w);
    bool current = int(i) == _current;
    CGRect r = CGRectMake(x0, current ? 0 : 4, std::max<CGFloat>(x1 - x0 - 1, 1),
                          b.size.height - (current ? 0 : 8));
    UIColor* color = current ? [XeniaTheme textPrimary]
                             : [[XeniaTheme accent] colorWithAlphaComponent:i % 2 ? 0.55 : 0.8];
    [color setFill];
    [[UIBezierPath bezierPathWithRoundedRect:r cornerRadius:2] fill];
  }
}
- (int)passAt:(CGPoint)point {
  if (_edges.size() < 2) {
    return -1;
  }
  CGFloat f = std::clamp<CGFloat>(point.x / self.bounds.size.width, 0, 0.9999);
  auto it = std::upper_bound(_edges.begin(), _edges.end(), f);
  return std::clamp(int(it - _edges.begin()) - 1, 0, int(_edges.size()) - 2);
}
- (void)pick:(UITouch*)touch {
  int pass = [self passAt:[touch locationInView:self]];
  if (pass >= 0 && pass != _selectedPass) {
    _selectedPass = pass;
    [self sendActionsForControlEvents:UIControlEventValueChanged];
  }
}
// VoiceOver: swipe up or down for the next or previous pass.
- (void)stepBy:(int)delta {
  int count = int(_edges.size()) - 1;
  if (count <= 0) {
    return;
  }
  _selectedPass = std::clamp((_current >= 0 ? _current : 0) + delta, 0, count - 1);
  [self sendActionsForControlEvents:UIControlEventValueChanged];
}
- (void)accessibilityIncrement {
  [self stepBy:1];
}
- (void)accessibilityDecrement {
  [self stepBy:-1];
}
- (BOOL)beginTrackingWithTouch:(UITouch*)touch withEvent:(UIEvent*)event {
  _selectedPass = -1;
  [self pick:touch];
  return YES;
}
- (BOOL)continueTrackingWithTouch:(UITouch*)touch withEvent:(UIEvent*)event {
  [self pick:touch];
  return YES;
}
@end

// The render target, drawn by the viewer's replay thread.
@interface XeniaTraceRenderView : UIView
@property(nonatomic, assign) TraceViewer* viewer;
@end

@implementation XeniaTraceRenderView
+ (Class)layerClass {
  return [CAMetalLayer class];
}
- (instancetype)initWithFrame:(CGRect)frame {
  if ((self = [super initWithFrame:frame])) {
    CAMetalLayer* layer = (CAMetalLayer*)self.layer;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    layer.device = device;
    [device release];
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = YES;
    layer.opaque = YES;
  }
  return self;
}
- (void)layoutSubviews {
  [super layoutSubviews];
  CAMetalLayer* layer = (CAMetalLayer*)self.layer;
  CGFloat scale = self.window ? self.window.screen.scale : 2.0;
  layer.contentsScale = scale;
  CGSize size = CGSizeMake(std::max<CGFloat>(1, self.bounds.size.width * scale),
                           std::max<CGFloat>(1, self.bounds.size.height * scale));
  if (!CGSizeEqualToSize(layer.drawableSize, size)) {
    layer.drawableSize = size;
    if (self.viewer) {
      self.viewer->Redraw();
    }
  }
}
@end

// One pass in the list: index, shape, load/store and draws, GPU time with a
// bar against the most expensive pass.
@interface XeniaTracePassCell : UITableViewCell
@property(nonatomic, retain) UILabel* indexLabel;
@property(nonatomic, retain) UILabel* shapeLabel;
@property(nonatomic, retain) UILabel* actionsLabel;
@property(nonatomic, retain) UILabel* timeLabel;
@property(nonatomic, retain) UIView* barTrack;
@property(nonatomic, retain) UIView* bar;
@property(nonatomic, retain) UIView* marker;
@property(nonatomic, assign) CGFloat fraction;
@end

@implementation XeniaTracePassCell
- (instancetype)initWithStyle:(UITableViewCellStyle)style
              reuseIdentifier:(NSString*)reuseIdentifier {
  if ((self = [super initWithStyle:style reuseIdentifier:reuseIdentifier])) {
    self.backgroundColor = [XeniaTheme bgSurface];
    UIView* selected = [[[UIView alloc] init] autorelease];
    selected.backgroundColor = [XeniaTheme bgSurface2];
    self.selectedBackgroundView = selected;
    self.indexLabel = MakeLabel(12, UIFontWeightSemibold, [XeniaTheme textMuted]);
    self.indexLabel.font = Mono(12, UIFontWeightSemibold);
    self.indexLabel.textAlignment = NSTextAlignmentRight;
    self.shapeLabel = MakeLabel(14, UIFontWeightMedium, [XeniaTheme textPrimary]);
    self.actionsLabel = MakeLabel(11.5, UIFontWeightRegular, [XeniaTheme textSecondary]);
    self.timeLabel = MakeLabel(14, UIFontWeightSemibold, [XeniaTheme textPrimary]);
    self.timeLabel.font = Mono(14, UIFontWeightSemibold);
    self.timeLabel.textAlignment = NSTextAlignmentRight;
    self.barTrack = [[[UIView alloc] init] autorelease];
    self.barTrack.backgroundColor = [XeniaTheme bgSurface3];
    self.barTrack.layer.cornerRadius = 1.5;
    self.bar = [[[UIView alloc] init] autorelease];
    self.bar.layer.cornerRadius = 1.5;
    self.marker = [[[UIView alloc] init] autorelease];
    self.marker.backgroundColor = [XeniaTheme accent];
    self.marker.layer.cornerRadius = 1.5;
    for (UIView* v in @[
           self.indexLabel, self.shapeLabel, self.actionsLabel, self.timeLabel, self.barTrack,
           self.marker
         ]) {
      [self.contentView addSubview:v];
    }
    [self.barTrack addSubview:self.bar];
  }
  return self;
}
- (void)dealloc {
  [_indexLabel release];
  [_shapeLabel release];
  [_actionsLabel release];
  [_timeLabel release];
  [_barTrack release];
  [_bar release];
  [_marker release];
  [super dealloc];
}
- (void)layoutSubviews {
  [super layoutSubviews];
  CGRect b = self.contentView.bounds;
  CGFloat x = 12, w = b.size.width;
  self.marker.frame = CGRectMake(3, 10, 3, b.size.height - 20);
  self.indexLabel.frame = CGRectMake(x, 10, 26, 18);
  CGFloat left = x + 34, time_w = 76;
  self.shapeLabel.frame = CGRectMake(left, 9, w - left - time_w - 12, 20);
  self.timeLabel.frame = CGRectMake(w - time_w - 12, 9, time_w, 20);
  self.actionsLabel.frame = CGRectMake(left, 30, w - left - 12, 16);
  self.barTrack.frame = CGRectMake(left, b.size.height - 9, w - left - 12, 3);
  self.bar.frame = CGRectMake(0, 0, self.barTrack.bounds.size.width * self.fraction, 3);
}
@end

namespace {

// The traces to switch to.
UIMenu* XeniaTraceMenu(UIViewController* owner, NSString* current) {
  NSMutableArray<UIMenuElement*>* items = [NSMutableArray array];
  for (NSString* path in XeniaTraceViewerTraces()) {
    UIAction* action = [UIAction actionWithTitle:XeniaTraceViewerTitle(path)
                                           image:[UIImage systemImageNamed:@"film.stack"]
                                      identifier:nil
                                         handler:^(UIAction*) {
                                           XeniaTraceViewerOpenTrace(path, owner);
                                         }];
    if ([path.lastPathComponent isEqualToString:current.lastPathComponent]) {
      action.state = UIMenuElementStateOn;
      action.attributes = UIMenuElementAttributesDisabled;
    }
    [items addObject:action];
  }
  return [UIMenu menuWithTitle:@"Traces" children:items];
}

}  // namespace

NSArray<NSString*>* XeniaTraceViewerTraces() {
  NSString* folder = XeniaTraceViewerFolder();
  NSFileManager* files = [NSFileManager defaultManager];
  NSMutableArray<NSString*>* traces = [NSMutableArray array];
  NSMutableDictionary<NSString*, NSDate*>* dates = [NSMutableDictionary dictionary];
  for (NSString* f in [files contentsOfDirectoryAtPath:folder error:nil]) {
    if (![f.pathExtension isEqualToString:@"xtr"]) {
      continue;
    }
    NSString* path = [folder stringByAppendingPathComponent:f];
    [traces addObject:path];
    dates[path] =
        [files attributesOfItemAtPath:path error:nil].fileModificationDate ?: [NSDate distantPast];
  }
  [traces sortUsingComparator:^NSComparisonResult(NSString* x, NSString* y) {
    return [dates[y] compare:dates[x]];
  }];
  return traces;
}

@interface XeniaTraceViewerController
    : UIViewController <UITableViewDataSource, UITableViewDelegate>
@end

@implementation XeniaTraceViewerController {
  NSString* _tracePath;
  TraceViewer* _viewer;
  TraceViewer::State _state;
  std::vector<int> _ranked;
  BOOL _refreshQueued;
  // The viewer is deleted once both its replay has ended and the controller
  // has been closed.
  BOOL _replayEnded;
  BOOL _closed;
  BOOL _scrubbing;
  XeniaTraceRenderView* _renderView;
  UIView* _renderCard;
  UIButton* _titleButton;
  UIButton* _closeButton;
  BOOL _hasFinal;  // GPU Lab shows the presenter's final image
  // The controller's B and Menu handlers from before the viewer's, put back
  // when it closes.
  GCControllerButtonValueChangedHandler _savedB;
  GCControllerButtonValueChangedHandler _savedMenu;
  GCExtendedGamepad* _handledGamepad;
  UILabel* _positionLabel;
  UILabel* _statusLabel;
  UILabel* _passChip;
  UILabel* _indicativeBadge;
  UISegmentedControl* _modeControl;
  UISegmentedControl* _attachmentControl;
  UIView* _transport;
  UIButton* _backButton;
  UIButton* _playButton;
  UIButton* _drawButton;
  UIButton* _passButton;
  UIButton* _rateButton;
  UISlider* _scrubber;
  XeniaTraceTimeline* _timeline;
  UITableView* _table;
  // The ranking, in the summary card when that sits beside the list.
  UITableView* _rankTable;
  BOOL _summaryLeft;
  UIView* _summary;
  UILabel* _frameTimeLabel;
  UILabel* _frameDetailLabel;
}

- (instancetype)initWithTrace:(NSString*)path {
  if ((self = [super initWithNibName:nil bundle:nil])) {
    _tracePath = [path copy];
    _viewer = new TraceViewer();
    _hasFinal = XeniaTraceViewerIsGpuLab();
    _viewer->SetGpuLab(_hasFinal);
  }
  return self;
}

- (void)dealloc {
  // The viewer is gone by now: the replay holds the controller until it ends.
  [_tracePath release];
  [super dealloc];
}

- (UIButton*)transportButton:(NSString*)symbol action:(SEL)action label:(NSString*)label {
  UIButtonConfiguration* c = [UIButtonConfiguration plainButtonConfiguration];
  c.image = [UIImage systemImageNamed:symbol
                    withConfiguration:[UIImageSymbolConfiguration
                                          configurationWithPointSize:17
                                                              weight:UIImageSymbolWeightSemibold]];
  c.baseForegroundColor = [XeniaTheme textPrimary];
  UIButton* b = [UIButton buttonWithConfiguration:c primaryAction:nil];
  [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  b.accessibilityLabel = label;
  [_transport addSubview:b];
  return b;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [XeniaTheme bgPrimary];

  // The trace's name, and a menu of the others.
  UIButtonConfiguration* tc = [UIButtonConfiguration plainButtonConfiguration];
  tc.attributedTitle = [[[NSAttributedString alloc]
      initWithString:XeniaTraceViewerTitle(_tracePath)
          attributes:@{
            NSFontAttributeName : [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold]
          }] autorelease];
  tc.image = [UIImage systemImageNamed:@"chevron.down"
                     withConfiguration:[UIImageSymbolConfiguration
                                           configurationWithPointSize:11
                                                               weight:UIImageSymbolWeightBold]];
  tc.imagePlacement = NSDirectionalRectEdgeTrailing;
  tc.imagePadding = 6;
  tc.baseForegroundColor = [XeniaTheme textPrimary];
  tc.contentInsets = NSDirectionalEdgeInsetsZero;
  _titleButton = [[UIButton buttonWithConfiguration:tc primaryAction:nil] retain];
  _titleButton.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
  _titleButton.showsMenuAsPrimaryAction = YES;
  _titleButton.menu = XeniaTraceMenu(self, _tracePath.lastPathComponent);
  _positionLabel = [MakeLabel(12.5, UIFontWeightRegular, [XeniaTheme textSecondary]) retain];
  _positionLabel.font = Mono(12.5, UIFontWeightRegular);
  _statusLabel = [MakeLabel(12.5, UIFontWeightMedium, [XeniaTheme accent]) retain];
  _indicativeBadge = [MakeLabel(11, UIFontWeightSemibold, Amber()) retain];
  _indicativeBadge.text = @"INDICATIVE PASS TIMES";
  _indicativeBadge.textAlignment = NSTextAlignmentCenter;
  _indicativeBadge.backgroundColor = [Amber() colorWithAlphaComponent:0.14];
  _indicativeBadge.layer.cornerRadius = 10;
  _indicativeBadge.layer.masksToBounds = YES;
  _modeControl = [[UISegmentedControl alloc] initWithItems:@[ @"Step", @"Full speed" ]];
  _modeControl.selectedSegmentTintColor = [XeniaTheme accent];
  [_modeControl setTitleTextAttributes:@{NSForegroundColorAttributeName : [XeniaTheme accentFg]}
                              forState:UIControlStateSelected];
  [_modeControl
      setTitleTextAttributes:@{NSForegroundColorAttributeName : [XeniaTheme textSecondary]}
                    forState:UIControlStateNormal];
  [_modeControl addTarget:self
                   action:@selector(modeChanged:)
         forControlEvents:UIControlEventValueChanged];
  for (UIView* v in
       @[ _titleButton, _positionLabel, _statusLabel, _indicativeBadge, _modeControl ]) {
    [self.view addSubview:v];
  }

  _renderCard = [[UIView alloc] init];
  _renderCard.backgroundColor = [XeniaTheme bgSurface];
  _renderCard.layer.cornerRadius = XeniaRadiusXl;
  _renderCard.layer.cornerCurve = kCACornerCurveContinuous;
  _renderCard.layer.borderColor = [XeniaTheme border].CGColor;
  _renderCard.layer.borderWidth = 1;
  _renderCard.clipsToBounds = YES;
  [self.view addSubview:_renderCard];
  _renderView = [[XeniaTraceRenderView alloc] initWithFrame:CGRectZero];
  _renderView.viewer = _viewer;
  [_renderCard addSubview:_renderView];
  _passChip = [MakeLabel(12, UIFontWeightMedium, [XeniaTheme textPrimary]) retain];
  _passChip.backgroundColor = [XeniaTheme overlayLight];
  _passChip.layer.cornerRadius = 8;
  _passChip.layer.masksToBounds = YES;
  _passChip.textAlignment = NSTextAlignmentCenter;
  [_renderCard addSubview:_passChip];
  _attachmentControl = [[UISegmentedControl alloc]
      initWithItems:_hasFinal ? @[ @"Final", @"C0", @"C1", @"C2", @"C3", @"Depth" ]
                              : @[ @"C0", @"C1", @"C2", @"C3", @"Depth" ]];
  _attachmentControl.backgroundColor = [XeniaTheme overlayLight];
  _attachmentControl.selectedSegmentTintColor = [XeniaTheme bgSurface3];
  [_attachmentControl setTitleTextAttributes:@{
    NSForegroundColorAttributeName : [XeniaTheme textPrimary],
    NSFontAttributeName : [UIFont systemFontOfSize:11.5 weight:UIFontWeightSemibold]
  }
                                    forState:UIControlStateNormal];
  [_attachmentControl addTarget:self
                         action:@selector(attachmentChanged:)
               forControlEvents:UIControlEventValueChanged];
  [_renderCard addSubview:_attachmentControl];

  _transport = [[UIView alloc] init];
  _transport.backgroundColor = [XeniaTheme bgSurface];
  _transport.layer.cornerRadius = XeniaRadiusXl;
  _transport.layer.cornerCurve = kCACornerCurveContinuous;
  _transport.layer.borderColor = [XeniaTheme border].CGColor;
  _transport.layer.borderWidth = 1;
  [self.view addSubview:_transport];
  _backButton = [[self transportButton:@"backward.frame.fill"
                                action:@selector(stepBack)
                                 label:@"Back one draw"] retain];
  _playButton = [[self transportButton:@"play.fill" action:@selector(togglePlay)
                                 label:@"Play"] retain];
  _drawButton = [[self transportButton:@"forward.frame.fill"
                                action:@selector(stepDraw)
                                 label:@"Next draw"] retain];
  _passButton = [[self transportButton:@"forward.end.fill"
                                action:@selector(stepPass)
                                 label:@"Next pass"] retain];
  _rateButton = [[self transportButton:@"speedometer" action:nil label:@"Step speed"] retain];
  _rateButton.showsMenuAsPrimaryAction = YES;
  [self rebuildRateMenu];
  _scrubber = [[UISlider alloc] init];
  // A Mac's slider keeps the system's colours: the Mac idiom refuses track tints (an exception).
  if (!xe_host_is_mac()) {
    _scrubber.minimumTrackTintColor = [XeniaTheme accent];
    _scrubber.maximumTrackTintColor = [XeniaTheme bgSurface3];
  }
  _scrubber.continuous = YES;
  [_scrubber addTarget:self
                action:@selector(scrubStarted)
      forControlEvents:UIControlEventTouchDown];
  [_scrubber addTarget:self
                action:@selector(scrubbed:)
      forControlEvents:UIControlEventValueChanged];
  [_scrubber addTarget:self
                action:@selector(scrubCancelled)
      forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside];
  [_scrubber addTarget:self
                action:@selector(scrubCancelled)
      forControlEvents:UIControlEventTouchCancel];
  [_transport addSubview:_scrubber];
  _timeline = [[XeniaTraceTimeline alloc] initWithFrame:CGRectZero];
  [_timeline addTarget:self
                action:@selector(timelinePicked:)
      forControlEvents:UIControlEventValueChanged];
  [_transport addSubview:_timeline];

  _table = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStyleInsetGrouped];
  _table.backgroundColor = [UIColor clearColor];
  _table.separatorColor = [XeniaTheme border];
  _table.dataSource = self;
  _table.delegate = self;
  _table.rowHeight = 58;
  _table.sectionHeaderTopPadding = 6;
  [_table registerClass:XeniaTracePassCell.class forCellReuseIdentifier:@"pass"];
  [self.view addSubview:_table];
  _rankTable = [[UITableView alloc] initWithFrame:CGRectZero style:UITableViewStylePlain];
  _rankTable.backgroundColor = [UIColor clearColor];
  _rankTable.separatorColor = [XeniaTheme border];
  _rankTable.dataSource = self;
  _rankTable.delegate = self;
  _rankTable.rowHeight = 58;
  _rankTable.sectionHeaderTopPadding = 0;
  [_rankTable registerClass:XeniaTracePassCell.class forCellReuseIdentifier:@"pass"];
  _summary = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 320, 78)];
  _frameTimeLabel = [MakeLabel(30, UIFontWeightBold, [XeniaTheme textPrimary]) retain];
  _frameTimeLabel.font = Mono(30, UIFontWeightBold);
  _frameDetailLabel = [MakeLabel(12, UIFontWeightRegular, [XeniaTheme textSecondary]) retain];
  _frameDetailLabel.numberOfLines = 3;
  [_summary addSubview:_frameTimeLabel];
  [_summary addSubview:_frameDetailLabel];

  XeniaTraceViewerController* weak = self;  // lives as long as the app
  _viewer->SetChangeCallback([weak]() {
    dispatch_async(dispatch_get_main_queue(), ^{
      [weak queueRefresh];
    });
  });
  _viewer->SetLayer((__bridge void*)_renderView.layer);
  // In the top bar of every layout; hidden only where nothing is under the
  // viewer to return to (Trace Bench opened on one trace).
  UIButtonConfiguration* cc = [UIButtonConfiguration grayButtonConfiguration];
  cc.image = [UIImage systemImageNamed:@"xmark"
                     withConfiguration:[UIImageSymbolConfiguration
                                           configurationWithPointSize:14
                                                               weight:UIImageSymbolWeightBold]];
  cc.baseForegroundColor = [XeniaTheme textPrimary];
  cc.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  _closeButton = [[UIButton buttonWithConfiguration:cc primaryAction:nil] retain];
  _closeButton.accessibilityLabel = @"Close";
  _closeButton.accessibilityHint = @"Ends the replay and returns to GPU Lab";
  [_closeButton addTarget:self
                   action:@selector(close)
         forControlEvents:UIControlEventTouchUpInside];
  [self.view addSubview:_closeButton];
  [self startReplay];
  [self refresh];
}

- (void)startReplay {
  TraceViewer* viewer = _viewer;
  std::string path = _tracePath.fileSystemRepresentation;
  bool full = cvars::trace_viewer_mode == "full";
  int open_pass = cvars::trace_viewer_pass;
  if (full) {
    viewer->SetMode(TraceViewer::Mode::kFullSpeed);
  } else if (open_pass >= 0) {
    viewer->SeekPassEnd(open_pass);
  }
  // The replay keeps the controller, and with it the callbacks into it, alive
  // until it has let go of the viewer.
  [self retain];
  XeniaTraceViewerStart(path, viewer, ^{
    _replayEnded = YES;
    [self deleteViewerIfDone];
  });
}

- (void)deleteViewerIfDone {
  if (_replayEnded && _closed && _viewer) {
    delete _viewer;
    _viewer = nullptr;
    [self release];
  }
}

- (void)quitReplay {
  if (_closed) {
    return;
  }
  _closed = YES;
  _viewer->SetLayer(nullptr);
  _viewer->Quit();
  [self deleteViewerIfDone];
}

// Shown when presented by an app that goes on after the replay (GPU Lab).
- (void)close {
  if (_closed) {
    return;
  }
  [self releaseControllerButtons];
  [self quitReplay];
  [self.presentingViewController dismissViewControllerAnimated:YES completion:nil];
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  _closeButton.hidden = !self.presentingViewController;
  [self claimControllerButtons];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(controllerConnected:)
                                               name:GCControllerDidConnectNotification
                                             object:nil];
}

- (void)viewDidDisappear:(BOOL)animated {
  [super viewDidDisappear:animated];
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [self releaseControllerButtons];
}

- (void)controllerConnected:(NSNotification*)note {
  [self claimControllerButtons];
}

// B and Menu on a controller close the viewer, as Esc does on a keyboard.
- (void)claimControllerButtons {
  if (_closeButton.hidden || _handledGamepad) {
    return;
  }
  for (GCController* controller in GCController.controllers) {
    GCExtendedGamepad* pad = controller.extendedGamepad;
    if (!pad) {
      continue;
    }
    _handledGamepad = [pad retain];
    _savedB = [pad.buttonB.pressedChangedHandler copy];
    _savedMenu = [pad.buttonMenu.pressedChangedHandler copy];
    XeniaTraceViewerController* viewer_controller = self;  // retained by the copied block
    GCControllerButtonValueChangedHandler handler =
        ^(GCControllerButtonInput*, float, BOOL pressed) {
          if (pressed) {
            [viewer_controller close];
          }
        };
    pad.buttonB.pressedChangedHandler = handler;
    pad.buttonMenu.pressedChangedHandler = handler;
    return;
  }
}

- (void)releaseControllerButtons {
  if (!_handledGamepad) {
    return;
  }
  _handledGamepad.buttonB.pressedChangedHandler = _savedB;
  _handledGamepad.buttonMenu.pressedChangedHandler = _savedMenu;
  [_savedB release];
  [_savedMenu release];
  _savedB = nil;
  _savedMenu = nil;
  [_handledGamepad release];
  _handledGamepad = nil;
}

- (NSArray<UIKeyCommand*>*)keyCommands {
  UIKeyCommand* escape = [UIKeyCommand keyCommandWithInput:UIKeyInputEscape
                                             modifierFlags:0
                                                    action:@selector(close)];
  escape.wantsPriorityOverSystemBehavior = YES;
  return _closeButton.hidden ? @[] : @[ escape ];
}

- (void)queueRefresh {
  if (_refreshQueued) {
    return;
  }
  _refreshQueued = YES;
  dispatch_async(dispatch_get_main_queue(), ^{
    _refreshQueued = NO;
    [self refresh];
  });
}

- (void)rebuildRateMenu {
  NSMutableArray* items = [NSMutableArray array];
  for (int rate : {2, 10, 30, 60, 120}) {
    UIAction* a = [UIAction actionWithTitle:[NSString stringWithFormat:@"%d draws a second", rate]
                                      image:nil
                                 identifier:nil
                                    handler:^(UIAction*) {
                                      _viewer->SetStepRate(float(rate));
                                    }];
    a.state = int(_state.step_rate) == rate ? UIMenuElementStateOn : UIMenuElementStateOff;
    [items addObject:a];
  }
  _rateButton.menu = [UIMenu menuWithTitle:@"Step speed" children:items];
}

- (void)refresh {
  if (!_viewer) {
    return;
  }
  int old_rate = int(_state.step_rate);
  _state = _viewer->GetState();
  const TraceViewer::State& s = _state;
  bool step = s.mode == TraceViewer::Mode::kStep;
  _modeControl.selectedSegmentIndex = step ? 0 : 1;

  if (!s.status.empty()) {
    _statusLabel.text = s.finished ? ToNS(s.status) : [ToNS(s.status) stringByAppendingString:@"…"];
  } else {
    _statusLabel.text =
        s.loaded ? (step ? (s.playing ? @"Playing" : @"Paused") : @"Full speed") : @"Loading…";
  }
  if (s.frame_count) {
    NSString* command =
        s.command < 0 ? @"start"
                      : [NSString stringWithFormat:@"%d / %d", s.command + 1, s.command_count];
    _positionLabel.text =
        [NSString stringWithFormat:@"Frame %d / %d   ·   command %@   ·   %u draws", s.frame + 1,
                                   s.frame_count, command, s.frame_draws];
  }

  UIImageSymbolConfiguration* sc =
      [UIImageSymbolConfiguration configurationWithPointSize:17 weight:UIImageSymbolWeightSemibold];
  UIButtonConfiguration* pc = _playButton.configuration;
  pc.image = [UIImage systemImageNamed:s.playing ? @"pause.fill" : @"play.fill"
                     withConfiguration:sc];
  _playButton.configuration = pc;
  _playButton.accessibilityLabel = s.playing ? @"Pause" : @"Play";
  [_timeline setPasses:s.passes current:s.current_pass];
  for (UIControl* c in
       @[ _backButton, _drawButton, _passButton, _scrubber, _playButton, _timeline ]) {
    c.enabled = s.loaded;
  }
  _rateButton.enabled = s.loaded && step;
  if (old_rate != int(s.step_rate)) {
    [self rebuildRateMenu];
  }
  if (!_scrubbing) {
    _scrubber.maximumValue = std::max(0, s.command_count - 1);
    _scrubber.value = std::max(0, s.command);
  }

  // The pass on screen.
  if (s.view_width) {
    const TraceViewer::Pass* pass = s.current_pass >= 0 && size_t(s.current_pass) < s.passes.size()
                                        ? &s.passes[s.current_pass]
                                        : nullptr;
    NSString* what = s.attachment == 5   ? @"Final image"
                     : s.attachment == 4 ? @"Depth"
                                         : [NSString stringWithFormat:@"C%d", s.attachment];
    NSMutableString* chip = [NSMutableString string];
    if (pass && s.attachment != 5) {
      [chip appendFormat:@"Pass %d   ", s.current_pass + 1];
    }
    if (s.attachment == 5) {
      [chip appendFormat:@"%@   %u×%u", what, s.view_width, s.view_height];
    } else {
      [chip appendFormat:@"%@ %@   %u×%u", what, ToNS(s.attachment_format), s.view_width,
                         s.view_height];
    }
    if (s.view_samples > 1) {
      [chip appendFormat:@" · %u× MSAA", s.view_samples];
    }
    _passChip.text = chip;
    _passChip.hidden = NO;
  } else {
    _passChip.hidden = YES;
  }
  for (NSInteger i = 0; i < _attachmentControl.numberOfSegments; ++i) {
    [_attachmentControl setEnabled:(s.attachments_mask >> AttachmentOfSegment(i, _hasFinal)) & 1
                 forSegmentAtIndex:i];
  }
  _attachmentControl.selectedSegmentIndex = s.attachment >= 0
                                                ? SegmentOfAttachment(s.attachment, _hasFinal)
                                                : UISegmentedControlNoSegment;

  // Ranking.
  _ranked.clear();
  for (size_t i = 0; i < s.passes.size(); ++i) {
    if (s.passes[i].gpu_ms >= 0.0) {
      _ranked.push_back(int(i));
    }
  }
  std::stable_sort(_ranked.begin(), _ranked.end(),
                   [&](int a, int b) { return s.passes[a].gpu_ms > s.passes[b].gpu_ms; });
  if (_ranked.size() > 5) {
    _ranked.resize(5);
  }

  _frameTimeLabel.text = s.frame_gpu_ms >= 0 ? Milliseconds(s.frame_gpu_ms) : @"–";
  if (!s.timing_supported && s.loaded) {
    _frameDetailLabel.text = @"GPU frame time. This GPU has no stage-boundary "
                             @"counters, so passes are not timed.";
  } else if (_hasFinal) {
    // GPU Lab: the frame time as a running game has it, the passes apart.
    if (s.measured_frames) {
      NSMutableString* detail = [NSMutableString
          stringWithFormat:@"GPU per frame, whole frame, median of %u warmed-up runs (%@ to %@)",
                           s.measured_frames, Milliseconds(s.frame_gpu_min_ms),
                           Milliseconds(s.frame_gpu_max_ms)];
      if (s.breakdown_runs) {
        [detail appendFormat:@"\nPer-pass breakdown, %zu passes, adds timing overhead: passes "
                             @"%@, frame %@ while timed",
                             s.passes.size(), Milliseconds(s.passes_gpu_ms),
                             Milliseconds(s.breakdown_frame_ms)];
      }
      _frameDetailLabel.text = detail;
    } else {
      _frameDetailLabel.text =
          s.status.empty() ? @"Measuring…" : @"Warming up the GPU, then measuring whole frames…";
    }
  } else if (s.measured_frames) {
    _frameDetailLabel.text = [NSString
        stringWithFormat:@"GPU per frame, mean of %u full-speed run%@ · passes %@ · %zu passes",
                         s.measured_frames, s.measured_frames == 1 ? @"" : @"s",
                         Milliseconds(s.passes_gpu_ms), s.passes.size()];
  } else {
    _frameDetailLabel.text = @"Measuring at full speed…";
  }
  [self.view setNeedsLayout];
  [_table reloadData];
  if (_summaryLeft) {
    [_rankTable reloadData];
  }
  if (s.current_pass >= 0 && size_t(s.current_pass) < s.passes.size() && s.playing) {
    [_table scrollToRowAtIndexPath:[NSIndexPath indexPathForRow:s.current_pass inSection:1]
                  atScrollPosition:UITableViewScrollPositionMiddle
                          animated:NO];
  }
}

- (void)viewWillLayoutSubviews {
  [super viewWillLayoutSubviews];
  // Everything lies inside the safe area, on all four sides: a phone's notch
  // or island, the home indicator, and a system status column on either side
  // (the Duo has one on the right in portrait).
  UIEdgeInsets safe = self.view.safeAreaInsets;
  CGRect b = UIEdgeInsetsInsetRect(self.view.bounds, safe);
  CGFloat pad = 12;
  b = CGRectInset(b, pad, 6);
  BOOL wide = b.size.width > b.size.height;
  CGFloat panel_w = wide ? std::min<CGFloat>(380, b.size.width * 0.38) : b.size.width;
  CGFloat main_w = wide ? b.size.width - panel_w - pad : b.size.width;
  CGFloat x = b.origin.x, y = b.origin.y;
  CGFloat bottom = b.origin.y + b.size.height;

  // Top bar: Close, then the title and status with the position under them;
  // the mode beside them when wide, under them when not.
  const CGFloat close_w = 36, close_gap = 8;
  CGFloat left = x + close_w + close_gap;
  CGFloat mode_w = wide ? 190 : main_w;
  CGFloat text_w = (wide ? main_w - mode_w - 12 : main_w) - close_w - close_gap;
  _closeButton.frame = CGRectMake(x, y, close_w, close_w);
  _titleButton.frame = CGRectMake(left, y - 2, std::max<CGFloat>(text_w - 130, 60), 24);
  _statusLabel.frame = CGRectMake(left + text_w - 124, y + 2, 120, 16);
  _statusLabel.textAlignment = NSTextAlignmentRight;
  _positionLabel.frame = CGRectMake(left, y + 20, text_w, 16);
  if (wide) {
    _modeControl.frame = CGRectMake(x + main_w - mode_w, y + 3, mode_w, 30);
    y += 42;
  } else {
    _modeControl.frame = CGRectMake(x, y + 42, mode_w, 30);
    y += 80;
  }

  CGFloat transport_h = 90;
  // As tall as a 16:9 frame at full width, the same for every pass so the
  // layout holds still; when wide (a foldable's inner display, a tablet), the
  // frame summary takes the height left under the transport if it fits.
  CGFloat aspect = 16.0 / 9.0;
  CGFloat summary_h = 98;
  CGFloat render_h;
  BOOL summary_left = NO;
  if (wide) {
    CGFloat avail = bottom - y - transport_h - 8;
    render_h = std::min(avail, std::max<CGFloat>(main_w / aspect, avail * 0.55));
    summary_left = avail - render_h >= summary_h + 8;
    if (!summary_left) {
      render_h = avail;
    }
  } else {
    render_h = std::min<CGFloat>(main_w * 9.0 / 16.0, b.size.height * 0.36);
  }
  _renderCard.frame = CGRectMake(x, y, main_w, render_h);
  _renderView.frame = _renderCard.bounds;
  [_renderView layoutIfNeeded];
  CGSize chip = [_passChip sizeThatFits:CGSizeMake(main_w, 24)];
  _passChip.frame = CGRectMake(10, 10, std::min<CGFloat>(chip.width + 20, main_w - 20), 24);
  CGFloat att_w = std::min<CGFloat>(_hasFinal ? 300 : 260, main_w - 20);
  _attachmentControl.frame = CGRectMake(main_w - att_w - 10, render_h - 38, att_w, 28);
  y += render_h + 8;

  _transport.frame = CGRectMake(x, y, main_w, transport_h);
  _timeline.frame = CGRectMake(14, 10, main_w - 28, 24);
  CGFloat bx = 6;
  for (UIButton* button in @[ _backButton, _playButton, _drawButton, _passButton ]) {
    button.frame = CGRectMake(bx, 41, 44, 44);
    bx += 44;
  }
  _rateButton.frame = CGRectMake(main_w - 50, 41, 44, 44);
  _scrubber.frame = CGRectMake(bx + 10, 48, main_w - bx - 70, 30);
  y += transport_h + 8;

  CGFloat px = x + main_w + pad;
  const CGFloat badge_w = 150;
  if (summary_left != _summaryLeft) {
    _summaryLeft = summary_left;
    [_table reloadData];
    [_rankTable reloadData];
  }
  if (summary_left) {
    // Its own card under the transport, with the ranking; the list has the
    // passes only.
    _table.tableHeaderView = nil;
    [self.view addSubview:_summary];
    [_summary addSubview:_rankTable];
    CGFloat card_h = bottom - y;
    _summary.frame = CGRectMake(x, y, main_w, card_h);
    _summary.clipsToBounds = YES;
    _rankTable.frame = CGRectMake(0, summary_h, main_w, card_h - summary_h);
    _summary.backgroundColor = [XeniaTheme bgSurface];
    _summary.layer.cornerRadius = XeniaRadiusXl;
    _summary.layer.cornerCurve = kCACornerCurveContinuous;
    _frameTimeLabel.frame = CGRectMake(16, 8, main_w - 32 - badge_w, 36);
    _frameDetailLabel.frame = CGRectMake(16, 44, main_w - 32, summary_h - 48);
    _indicativeBadge.frame = CGRectMake(x + main_w - badge_w - 12, y + 14, badge_w, 20);
    _table.frame = CGRectMake(px - 16, b.origin.y, panel_w + 16 + pad, b.size.height + 6);
  } else {
    // The frame time stays put above the list, which scrolls under it.
    [_rankTable removeFromSuperview];
    _table.tableHeaderView = nil;
    [self.view addSubview:_summary];
    CGRect card =
        wide ? CGRectMake(px, b.origin.y, panel_w, summary_h) : CGRectMake(x, y, main_w, summary_h);
    _summary.backgroundColor = [UIColor clearColor];
    _summary.layer.cornerRadius = 0;
    _summary.frame = card;
    _frameTimeLabel.frame = CGRectMake(4, 4, card.size.width - 8 - badge_w, 36);
    _frameDetailLabel.frame = CGRectMake(4, 40, card.size.width - 8, summary_h - 44);
    _indicativeBadge.frame =
        CGRectMake(CGRectGetMaxX(card) - badge_w, card.origin.y + 10, badge_w, 20);
    CGFloat table_x = wide ? px - 16 : x - 16;
    CGFloat table_w = wide ? panel_w + 16 + pad : main_w + 32;
    _table.frame =
        CGRectMake(table_x, CGRectGetMaxY(card), table_w, bottom + 6 - CGRectGetMaxY(card));
  }
  [self.view bringSubviewToFront:_indicativeBadge];
  [self.view bringSubviewToFront:_closeButton];
}

// Actions.
- (void)modeChanged:(UISegmentedControl*)control {
  _viewer->SetMode(control.selectedSegmentIndex == 0 ? TraceViewer::Mode::kStep
                                                     : TraceViewer::Mode::kFullSpeed);
}
- (void)attachmentChanged:(UISegmentedControl*)control {
  _viewer->ShowAttachment(AttachmentOfSegment(control.selectedSegmentIndex, _hasFinal));
}
- (void)togglePlay {
  if (_state.mode == TraceViewer::Mode::kFullSpeed) {
    _viewer->SetMode(TraceViewer::Mode::kStep);
  } else {
    _viewer->SetPlaying(!_state.playing);
  }
}
- (void)stepBack {
  _viewer->StepBack();
}
- (void)stepDraw {
  _viewer->StepDraw();
}
- (void)stepPass {
  _viewer->StepPass();
}
- (void)scrubStarted {
  _scrubbing = YES;
}
- (void)scrubCancelled {
  _scrubbing = NO;
}
- (void)scrubbed:(UISlider*)slider {
  _viewer->SeekCommand(int(lroundf(slider.value)));
}
- (void)timelinePicked:(XeniaTraceTimeline*)timeline {
  _viewer->SeekPassEnd(timeline.selectedPass);
}

// Table: the ranking, then every pass in order.
// The ranking is section 0 of the list, or all of the summary card's table.
- (BOOL)isRanking:(UITableView*)tableView section:(NSInteger)section {
  return tableView == _rankTable || section == 0;
}
- (NSInteger)numberOfSectionsInTableView:(UITableView*)tableView {
  return tableView == _rankTable ? 1 : 2;
}
- (NSInteger)tableView:(UITableView*)tableView numberOfRowsInSection:(NSInteger)section {
  if (tableView == _table && section == 0 && _summaryLeft) {
    return 0;
  }
  return [self isRanking:tableView section:section] ? NSInteger(_ranked.size())
                                                    : NSInteger(_state.passes.size());
}
- (NSString*)tableView:(UITableView*)tableView titleForHeaderInSection:(NSInteger)section {
  if ([self isRanking:tableView section:section]) {
    return _ranked.empty() || (tableView == _table && _summaryLeft) ? nil : @"Most expensive";
  }
  return _hasFinal ? [NSString stringWithFormat:@"Passes · %zu · per-pass times add overhead",
                                                _state.passes.size()]
                   : [NSString stringWithFormat:@"Passes · %zu", _state.passes.size()];
}
- (void)tableView:(UITableView*)tableView
    willDisplayHeaderView:(UIView*)view
               forSection:(NSInteger)section {
  if ([view isKindOfClass:UITableViewHeaderFooterView.class]) {
    UIListContentConfiguration* c =
        [(UITableViewHeaderFooterView*)view defaultContentConfiguration];
    c.text = [self tableView:tableView titleForHeaderInSection:section];
    c.textProperties.color = [XeniaTheme textMuted];
    c.textProperties.font = [UIFont systemFontOfSize:12 weight:UIFontWeightSemibold];
    ((UITableViewHeaderFooterView*)view).contentConfiguration = c;
  }
}
- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  XeniaTracePassCell* cell = [tableView dequeueReusableCellWithIdentifier:@"pass"
                                                             forIndexPath:indexPath];
  bool ranked = [self isRanking:tableView section:indexPath.section];
  int index = ranked ? _ranked[indexPath.row] : int(indexPath.row);
  const TraceViewer::Pass& pass = _state.passes[index];
  double max_ms = _ranked.empty() ? 0.0 : _state.passes[_ranked[0]].gpu_ms;
  bool current = index == _state.current_pass;
  cell.indexLabel.text = [NSString stringWithFormat:@"%d", index + 1];
  cell.shapeLabel.text = PassShape(pass);
  cell.actionsLabel.text = PassActions(pass);
  if (ranked && _state.frame_gpu_ms > 0 && pass.gpu_ms >= 0) {
    cell.actionsLabel.text =
        [NSString stringWithFormat:@"%.0f%% of the frame   ·   %@",
                                   100.0 * pass.gpu_ms / _state.frame_gpu_ms, PassActions(pass)];
  }
  if (pass.vertex_ms >= 0 || pass.fragment_ms >= 0) {
    cell.actionsLabel.text =
        [NSString stringWithFormat:@"%@   ·   VS %@  FS %@", cell.actionsLabel.text,
                                   Milliseconds(pass.vertex_ms), Milliseconds(pass.fragment_ms)];
  }
  cell.timeLabel.text = Milliseconds(pass.gpu_ms);
  cell.fraction = max_ms > 0 && pass.gpu_ms > 0 ? CGFloat(pass.gpu_ms / max_ms) : 0;
  cell.bar.backgroundColor = ranked && indexPath.row == 0 ? Amber() : [XeniaTheme accent];
  cell.marker.hidden = !current;
  cell.backgroundColor =
      current ? [[XeniaTheme accent] colorWithAlphaComponent:0.12] : [XeniaTheme bgSurface];
  cell.indexLabel.textColor = current ? [XeniaTheme accent] : [XeniaTheme textMuted];
  [cell setNeedsLayout];
  return cell;
}
- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  int index = [self isRanking:tableView section:indexPath.section] ? _ranked[indexPath.row]
                                                                   : int(indexPath.row);
  _viewer->SeekPassEnd(index);
}
@end

// The traces in Documents, for opening one.
@interface XeniaTracePickerController : UITableViewController
@end

@implementation XeniaTracePickerController {
  NSArray<NSString*>* _traces;
}
- (void)viewDidLoad {
  [super viewDidLoad];
  self.title = @"Trace Bench";
  self.view.backgroundColor = [XeniaTheme bgPrimary];
  self.tableView.backgroundColor = [XeniaTheme bgPrimary];
  _traces = [XeniaTraceViewerTraces() retain];
  if (!_traces.count) {
    UILabel* empty = MakeLabel(15, UIFontWeightRegular, [XeniaTheme textSecondary]);
    empty.numberOfLines = 0;
    empty.textAlignment = NSTextAlignmentCenter;
    empty.text = @"No traces yet. Open an .xtr file with Trace Bench from Files or "
                 @"the share sheet, or copy it into Trace Bench's Documents.";
    self.tableView.backgroundView = empty;
  }
}
- (void)dealloc {
  [_traces release];
  [super dealloc];
}
- (NSInteger)tableView:(UITableView*)tableView numberOfRowsInSection:(NSInteger)section {
  return NSInteger(_traces.count);
}
- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  UITableViewCell* cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle
                                                  reuseIdentifier:nil] autorelease];
  NSString* name = _traces[indexPath.row];
  NSDictionary* attributes = [[NSFileManager defaultManager] attributesOfItemAtPath:name error:nil];
  UIListContentConfiguration* c = [cell defaultContentConfiguration];
  c.text = name.stringByDeletingPathExtension;
  c.textProperties.color = [XeniaTheme textPrimary];
  c.secondaryText = [NSString stringWithFormat:@"%.1f MB", [attributes fileSize] / 1048576.0];
  c.secondaryTextProperties.color = [XeniaTheme textSecondary];
  c.image = [UIImage systemImageNamed:@"film.stack"];
  c.imageProperties.tintColor = [XeniaTheme accent];
  cell.contentConfiguration = c;
  cell.backgroundColor = [XeniaTheme bgSurface];
  cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
  return cell;
}
- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  // One trace per launch: the replay owns the process's emulator.
  XeniaTraceViewerController* viewer =
      [[[XeniaTraceViewerController alloc] initWithTrace:_traces[indexPath.row]] autorelease];
  self.view.window.rootViewController = viewer;
}
@end

void XeniaTraceViewerQuit(UIViewController* viewer) {
  if ([viewer isKindOfClass:XeniaTraceViewerController.class]) {
    [(XeniaTraceViewerController*)viewer quitReplay];
  }
}

UIViewController* XeniaTraceViewerRootController(NSString* trace_path) {
  if (trace_path.length) {
    return [[[XeniaTraceViewerController alloc] initWithTrace:trace_path] autorelease];
  }
  UINavigationController* navigation = [[[UINavigationController alloc]
      initWithRootViewController:[[[XeniaTracePickerController alloc]
                                     initWithStyle:UITableViewStyleInsetGrouped] autorelease]]
      autorelease];
  navigation.navigationBar.prefersLargeTitles = YES;
  return navigation;
}
