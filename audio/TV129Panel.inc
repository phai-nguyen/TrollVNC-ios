// SPDX-License-Identifier: GPL-2.0-only
#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>
#import <AVKit/AVRoutePickerView.h>

// The user selects an actual system route. Never activate a recording
// session, synthesize taps or change the volume of the source application.
@interface TV129Panel : UIViewController
@property(nonatomic,strong) UILabel *routeLabel;
@end

@implementation TV129Panel
- (UILabel *)line:(NSString *)text style:(UIFontTextStyle)style {
    UILabel *l=[UILabel new];
    l.text=text;
    l.numberOfLines=0;
    l.font=[UIFont preferredFontForTextStyle:style];
    l.adjustsFontForContentSizeCategory=YES;
    return l;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.title=@"Âm thanh";
    self.view.backgroundColor=UIColor.systemBackgroundColor;
    UIScrollView *scroll=[UIScrollView new];
    scroll.translatesAutoresizingMaskIntoConstraints=NO;
    [self.view addSubview:scroll];
    self.routeLabel=[self line:@"" style:UIFontTextStyleSubheadline];
    self.routeLabel.textColor=UIColor.secondaryLabelColor;
    AVRoutePickerView *picker=[AVRoutePickerView new];
    picker.prioritizesVideoDevices=NO;
    picker.activeTintColor=UIColor.systemGreenColor;
    picker.accessibilityLabel=@"Chọn loa AirPlay";
    [picker.widthAnchor constraintEqualToConstant:64].active=YES;
    [picker.heightAnchor constraintEqualToConstant:64].active=YES;
    UIStackView *row=[[UIStackView alloc] initWithArrangedSubviews:@[picker]];
    row.axis=UILayoutConstraintAxisVertical;
    row.alignment=UIStackViewAlignmentCenter;
    UILabel *note=[self line:@"Nếu không thấy loa, mở Trung tâm điều khiển trên A11, nhấn AirPlay ở ô phát nhạc. Không bật Phản chiếu màn hình. Khi kết thúc, chọn lại iPhone trước khi ngắt kết nối." style:UIFontTextStyleFootnote];
    note.textColor=UIColor.secondaryLabelColor;
    UIStackView *stack=[[UIStackView alloc] initWithArrangedSubviews:@[
        [self line:@"Chọn nơi phát tiếng" style:UIFontTextStyleTitle2],self.routeLabel,
        [self line:@"Chỉ A11" style:UIFontTextStyleHeadline],
        [self line:@"Chọn iPhone trong danh sách loa để phát ngay trên máy này." style:UIFontTextStyleBody],
        [self line:@"Chỉ A14 · AirPlay thử nghiệm" style:UIFontTextStyleHeadline],
        [self line:@"Bật Nhận AirPlay trên Receiver 0.3.29 trước khi kết nối. Giữ Receiver đang mở. Phát nhạc trên A11, nhấn biểu tượng bên dưới và chỉ chọn TrollVNC A14." style:UIFontTextStyleBody],
        row,note]];
    stack.translatesAutoresizingMaskIntoConstraints=NO;
    stack.axis=UILayoutConstraintAxisVertical;
    stack.spacing=14;
    [scroll addSubview:stack];
    UILayoutGuide *g=self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:g.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:g.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:g.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:g.trailingAnchor],
        [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:18],
        [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-18],
        [stack.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor constant:20],
        [stack.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor constant:-20],
        [stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-40]
    ]];
    for (NSString *name in @[AVAudioSessionRouteChangeNotification, UIApplicationDidBecomeActiveNotification])
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(refreshRoute:) name:name object:nil];
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self refreshRoute:nil];
}
- (void)refreshRoute:(NSNotification *)notification {
    dispatch_async(dispatch_get_main_queue(), ^{
        NSMutableArray *names=[NSMutableArray array];
        for (AVAudioSessionPortDescription *p in AVAudioSession.sharedInstance.currentRoute.outputs)
            if (p.portName.length) [names addObject:p.portName];
        self.routeLabel.text=names.count ?
            [@"Đầu ra iOS báo cho TrollVNC · " stringByAppendingString:[names componentsJoinedByString:@", "]] :
            @"Kiểm tra loa đang chọn trong ô phát nhạc của iOS.";
    });
}
@end
