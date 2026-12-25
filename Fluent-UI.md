# FileSync • Giao diện Fluent sáng cho MFC

Bản giao diện này dùng mã nguồn trong Source.zip do người dùng cung cấp. Bản phát hành giữ nguyên tên chương trình, thông tin phiên bản và cách nhận diện các bản Client. Đây là gói thử giao diện x64, chưa triển khai lên máy vận hành.

## Bố cục

- **Server** đặt tiêu đề, chỉ báo hoạt động và giới hạn mạng ở trên. Thẻ đầu chứa kết nối, lưu trữ, bộ lọc, lịch, Retention và thông tin ổ đĩa. Thẻ giữa dành phần lớn chiều rộng cho Client Host, bên phải là cây thư mục. Thẻ cuối chứa Processed, tốc độ nhận, ETA, thanh tiến độ và nhật ký.
- **Client** chia thành thẻ kết nối và thẻ nhật ký. Cửa sổ Source details dùng lại bố cục này theo quyền chỉnh sửa trước đây. Khi thay đổi kích thước, các ô nhập và nhật ký giãn theo cửa sổ.
- **Control** tách nhóm thao tác quản lý khỏi danh sách và nhóm điều khiển các nguồn. Bản FolderService giữ các thao tác riêng của bản này.
- **Hộp thoại phụ** gồm Copy Client EXE, cài đặt kết nối, xác nhận Manager và mật khẩu thoát. Giữ nguyên nút mặc định, quyền và thao tác xác nhận.
- Bảng Server giữ 16 cột. Ở 1.024 × 600, ưu tiên 5 cột đầu và có thể rút gọn đường dẫn dài. Kéo rộng cột hoặc cửa sổ để đọc thêm. Các cột chẩn đoán còn lại có thanh cuộn ngang.

## Quy ước hiển thị

| Thành phần | Màu |
| --- | --- |
| Nền cửa sổ | `#F1F5FA` |
| Thẻ bo góc | `#FFFFFF` |
| Viền và hàng xen kẽ | `#D5E0EC` và `#F6F9FD` |
| Chữ chính và phụ | `#162841` và `#4D637D` |
| Nút chính | `#0078D4` |
| Thanh tiến độ | `#0068C9` đến `#00AEC5` |
| Đang đồng bộ, hoàn tất, lỗi | `#0063B8`, `#00734C`, `#B6202F` |
| Tạm dừng và OFF | `#994D00` và `#46596F` |

Dùng Segoe UI, chữ đậm vừa cho tiêu đề. Nhãn trạng thái có chữ và biểu tượng. Khi bật High Contrast, ứng dụng ưu tiên bảng màu hệ thống. Khi Windows tắt hiệu ứng giao diện, các chuyển động được tắt.

**RX** là tốc độ nhận tải dữ liệu của Server, đơn vị MB/s thập phân. Số đo lấy từ cùng mẫu MiB/s mà Auto Disk Optimization đang có. Khi chức năng này tắt, RX hiện `--`. Giá trị này khác với mức sử dụng ổ đĩa hoặc tốc độ ghi vật lý.

**ETA** ước tính thời gian xử lý hàng đợi đang hoạt động theo số thao tác đã hoàn tất hoặc được bỏ qua theo chính sách. Ước tính cập nhật từ các mẫu cách nhau ít nhất 3 giây và làm mượt theo tốc độ gần đây. Hiện `--` khi chưa đủ mẫu, đang đếm lại, đã dừng, bộ đếm giảm, hết việc, không có tiến triển trong 15 giây hoặc vượt giới hạn hiển thị. Kích thước file khác nhau và yêu cầu mới sẽ làm ETA dao động. Phần trăm Processed vẫn dùng bộ đếm tệp duy nhất sẵn có, có cả tệp OFF đã xác minh. ETA và RX chỉ xuất hiện trên Server.

## Dùng bản chạy

- `Standard/FileServer.exe`, `Standard/FileClient.exe` và `Standard/FileClient_Zline.exe` là các đầu ra chuẩn của project. Giữ nguyên tên file vì hai bản Client chuẩn dùng cùng mã thực thi và chọn cấu hình theo tên.
- `FolderService/FileClient.exe` là bản biên dịch riêng cho mô hình đăng ký tại thư mục dữ liệu đã có. Chọn đúng bản đang sử dụng.
- Giao diện Control nằm trong mã Client. Quy trình hiện tại của Client vẫn quản lý bản FileClientControl.exe đã cài. Mở gói ZIP không tự thay đổi Control hoặc service đang chạy.
- Project dùng MFC động như bản gốc. Máy chạy cần các thư viện Visual C++ và MFC x64 tương thích. Ảnh trong thư mục Preview sử dụng dữ liệu minh họa với địa chỉ thử nghiệm.

## Tích hợp và build bằng Visual Studio 2022

Mở `FileSync.sln` với Desktop development with C++, MFC cho v143 và Windows SDK. Chọn Release, x64. Trong Developer Command Prompt tại thư mục gốc mã nguồn, có thể dùng các lệnh sau.

```bat
msbuild FileSync.sln /t:FileServer /p:Configuration=Release /p:Platform=x64
msbuild FileSync.sln /t:FileClient /p:Configuration=Release /p:Platform=x64
msbuild FileSync.sln /t:FileClient /p:Configuration=Release /p:Platform=x64 /p:FileSyncFolderService=true
```

Đầu ra chuẩn nằm ở `build/x64/Release`. Bản FolderService nằm ở thư mục con cùng tên.

1. `Common/FluentUi.h` đã bao gồm khai báo GDI+ và `#pragma comment(lib, "gdiplus.lib")`. Lớp `Surface` gọi GdiplusStartup và GdiplusShutdown theo vòng đời hộp thoại. Hàm `Buffered` dùng DC và bitmap bộ nhớ đệm cho WM_PAINT, WM_ERASEBKGND và WM_PRINTCLIENT.
2. Trong Resource Editor giữ nút kiểu Push Button hoặc Default Push Button cùng ID cũ. Lớp `ActionButton` kế thừa CButton và chuyển sang owner draw lúc chạy, giữ phím tắt và vai trò mặc định. Không đặt Owner Draw bằng tay. Giữ nguyên kiểu Check Box và kiểu Progress Control có dải 0–1000. Spinner dùng Static Text rỗng với ID duy nhất.
3. Khai báo `fsyn::fluent::Surface surface_;` trong lớp dialog. Gọi `surface_.Attach(*this, IDC_BTN_START);` sau khởi tạo MFC và gắn các control DDX. Dùng `Title`, `Heading`, `Subtle`, `Spinner` và `Cards` theo bố cục. Truyền hình chữ nhật theo pixel của vùng client, quy đổi đơn vị dialog bằng MapDialogRect. Với hộp thoại đơn giản, dùng `fsyn::fluent::Install` để tự giải phóng khi nhận WM_NCDESTROY.
4. Dùng `Busy` từ trạng thái UI hiện có. Thanh tiến độ đọc PBM_GETPOS và PBM_GETRANGE. Timer chuyển động chỉ vẽ lại control khi đang hoạt động và cửa sổ hiển thị. `FileServer/DashboardRate.h` chỉ dùng các số đếm trên UI. Không bổ sung thao tác quét tệp, ghi nhật ký hay đọc đĩa.
5. `Surface::List` thêm hàng xen kẽ cho danh sách chuẩn. Bảng Client Host giữ trình vẽ riêng trong `CFServerDlg::OnClientHealthDraw` để bảo toàn checkbox theo IP, lựa chọn nhiều dòng, báo cáo và nội dung nhãn gốc.

## Kiểm thử lại

Sau khi build các project ở trên, chạy trong x64 Developer Command Prompt có Python 3.

```bat
python Validation\FluentPreview.py
cl /nologo /std:c++17 /EHsc /ICommon /IFileServer Validation\FluentMetrics.cpp /Fo:build\FluentMetrics.obj /Fe:build\FluentMetrics.exe
build\FluentMetrics.exe
python Validation\VerifyFluent.py "%USERPROFILE%\Downloads\Source.zip"
msbuild FileSync.sln /t:Tests /p:Configuration=Release /p:Platform=x64
call Validation\RunParallel.cmd
call Validation\TimeLab.cmd
call Validation\HostUi.cmd
```

VerifyFluent cần bản Source.zip gốc để đối chiếu. FluentPreview dùng dữ liệu giả lập, dựng ảnh trong `build/FluentPreview` và kiểm tra vùng điều khiển. RunParallel và TimeLab dùng kết nối thử nghiệm cục bộ. Các tệp Validation gốc dùng đường dẫn VS 2022 Professional của môi trường build. Kết quả và phạm vi đã kiểm tra nằm trong `Fluent-Checks.txt`.
