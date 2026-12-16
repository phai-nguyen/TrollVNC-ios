// SPDX-License-Identifier: GPL-2.0-only
#import <UIKit/UIKit.h>
#import <MediaPlayer/MediaPlayer.h>
#import <AVFoundation/AVFoundation.h>
#import <ReplayKit/ReplayKit.h>
#import "TV128Control.h"
#import "TV128Wire.h"

@interface TV128Panel : UIViewController {
    UISegmentedControl *_choice;
    UILabel *_state, *_help, *_level;
    UIButton *_apply;
    RPSystemBroadcastPickerView *_picker;
    NSString *_session;
    NSTimer *_timer;
    BOOL _pending, _fetching, _local, _saving;
    NSInteger _mode;
}
@end

@implementation TV128Panel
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
    _state=[self line:@"Đang kiểm tra kết nối…" style:UIFontTextStyleSubheadline];
    _choice=[[UISegmentedControl alloc] initWithItems:@[@"Chỉ A11",@"Chỉ A14",@"Cả hai"]];
    _choice.selectedSegmentIndex=0;
    _choice.enabled=NO;
    [_choice addTarget:self action:@selector(selectOutput) forControlEvents:UIControlEventValueChanged];
    _level=[self line:@"" style:UIFontTextStyleHeadline];
    MPVolumeView *volume=[MPVolumeView new];
    volume.showsRouteButton=NO;
    [volume.heightAnchor constraintEqualToConstant:36].active=YES;
    _apply=[UIButton buttonWithType:UIButtonTypeSystem];
    [_apply setTitle:@"Xác nhận chế độ" forState:UIControlStateNormal];
    [_apply addTarget:self action:@selector(confirm) forControlEvents:UIControlEventTouchUpInside];
    _apply.enabled=NO;
    _help=[self line:@"" style:UIFontTextStyleBody];
    _picker=[[RPSystemBroadcastPickerView alloc] initWithFrame:CGRectMake(0,0,56,56)];
    _picker.preferredExtension=@"com.82flex.TrollVNCApp.Audio";
    _picker.showsMicrophoneButton=NO;
    _picker.hidden=YES;
    [_picker.widthAnchor constraintEqualToConstant:56].active=YES;
    [_picker.heightAnchor constraintEqualToConstant:56].active=YES;
    UIStackView *pickerRow=[[UIStackView alloc] initWithArrangedSubviews:@[_picker]];
    pickerRow.alignment=UIStackViewAlignmentCenter;
    pickerRow.axis=UILayoutConstraintAxisVertical;
    UILabel *note=[self line:@"TrollVNC chỉ gửi tiếng ứng dụng cho Receiver đã kết nối, bỏ qua hình và micro từ ReplayKit. Một số ứng dụng có thể không cho truyền tiếng. Thanh trên thay đổi âm lượng hệ thống A11. Khi dừng, hãy tăng lại nếu cần." style:UIFontTextStyleFootnote];
    note.textColor=UIColor.secondaryLabelColor;
    UIStackView *stack=[[UIStackView alloc] initWithArrangedSubviews:@[
        [self line:@"Nơi phát tiếng" style:UIFontTextStyleTitle2],_state,_choice,_level,
        volume,_apply,_help,pickerRow,note]];
    stack.translatesAutoresizingMaskIntoConstraints=NO;
    stack.axis=UILayoutConstraintAxisVertical;
    stack.spacing=14;
    [scroll addSubview:stack];
    UILayoutGuide *guide=self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:guide.topAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:guide.bottomAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:guide.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:guide.trailingAnchor],
        [stack.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor constant:18],
        [stack.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor constant:-18],
        [stack.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor constant:20],
        [stack.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor constant:-20],
        [stack.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-40]
    ]];
}
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    __weak typeof(self) weakSelf=self;
    _timer=[NSTimer scheduledTimerWithTimeInterval:0.65 repeats:YES block:^(NSTimer *timer) {
        [weakSelf refresh];
    }];
    [self refresh];
}
- (void)viewWillDisappear:(BOOL)animated {
    [_timer invalidate];
    _timer=nil;
    [super viewWillDisappear:animated];
}
- (void)selectOutput {
    _pending=YES;
    _picker.hidden=YES;
    [self displayVolume];
    if (!_choice.selectedSegmentIndex) [self confirm];
}
- (void)displayVolume {
    float v=AVAudioSession.sharedInstance.outputVolume;
    _level.text=[NSString stringWithFormat:@"Âm lượng A11 · %.0f%%",100*v];
    NSInteger choice=_choice.selectedSegmentIndex;
    BOOL ready=tv128Share((unsigned)choice,v);
    _apply.enabled=!_saving && _session && _pending && (!choice || (ready && _local));
    _picker.hidden=!(ready && !_pending && _session && _mode==choice);
    if (!_session) _help.text=@"Kết nối một Receiver v0.3.28 bằng mật khẩu trên cùng mạng Wi-Fi. Bật nhận âm thanh trước khi kết nối.";
    else if (!choice) _help.text=v>0?@"Tiếng ở lại A11.":@"Tăng âm lượng để nghe trên A11.";
    else if (!ready) _help.text=choice==1?@"Kéo âm lượng A11 về 0 rồi xác nhận. Giữ mức 0 để chỉ nghe trên A14.":@"Tăng âm lượng A11 rồi xác nhận để nghe trên cả hai máy.";
    else if (_pending && !_local) _help.text=@"Ngừng thao tác từ A14 trong 2 giây, sau đó xác nhận trực tiếp trên A11.";
    else if (_pending) _help.text=@"Nhấn Xác nhận chế độ để áp dụng lựa chọn. Chế độ cũ vẫn giữ đến khi xác nhận.";
    else _help.text=@"Trong 60 giây, nhấn nút tròn bên dưới, chọn TrollVNC Âm thanh rồi Bắt đầu truyền phát. Nhấn lại để dừng.";
}
- (void)accept:(NSDictionary *)d {
    _local=[d[@"local"] boolValue];
    NSString *session=d[@"id"];
    NSInteger mode=[d[@"mode"] integerValue];
    if (![session isEqual:_session] || mode!=_mode) {
        _pending=NO;
        _session=session;
        _mode=mode;
        _choice.selectedSegmentIndex=mode;
    }
    _choice.enabled=(_session!=nil);
    _state.text=_session?[NSString stringWithFormat:@"%@ · %@",d[@"host"],
        [d[@"live"] boolValue]?@"Đang truyền phát":(_mode?@"Đã chọn loa, chờ iOS":@"Chỉ A11")]:
        @"Chưa có Receiver hỗ trợ âm thanh";
    [self displayVolume];
}
- (void)refresh {
    [self displayVolume];
    if (_fetching || _saving) return;
    _fetching=YES;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0),^{
        NSDictionary *d=tv128Control(@"audio");
        dispatch_async(dispatch_get_main_queue(),^{
            self->_fetching=NO;
            if (!self->_saving) [self accept:d];
        });
    });
}
- (void)confirm {
    NSInteger choice=_choice.selectedSegmentIndex;
    if (!_session || (choice && !tv128Share((unsigned)choice,AVAudioSession.sharedInstance.outputVolume))) return;
    NSString *cmd=[NSString stringWithFormat:@"audio %@ %ld",_session,(long)choice];
    _saving=YES;
    _choice.enabled=NO;
    _apply.enabled=NO;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),^{
        NSDictionary *d=tv128Control(cmd);
        dispatch_async(dispatch_get_main_queue(),^{
            self->_saving=NO;
            if (choice && [d[@"id"] isEqual:self->_session] && ![d[@"local"] boolValue]) {
                [self accept:d];
                return;
            }
            self->_pending=NO;
            self->_session=nil;
            [self accept:d];
        });
    });
}
@end
