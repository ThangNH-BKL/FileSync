# FileSync Client quản lý các Windows Service độc lập

## Cài đặt

1. Nếu nguồn đang chạy bằng Client desktop, dùng **Exit** để dừng phiên cũ trước khi thêm vào service.
2. Đặt **FileClient.exe** từ gói đã xác minh trong thư mục dữ liệu và mở từ đó. Chương trình lấy chính thư mục chứa EXE làm nguồn và dùng lại Server IP, port và token đã lưu của tài khoản Windows hiện tại.
3. Chấp nhận UAC. Bộ cài đặt đặt **FileClientControl.exe** và bản chạy service **FileClient.exe** trong **%ProgramFiles%\FileSyncClient**. Mở bản EXE mới từ các thư mục dữ liệu khác để thêm nguồn.

Mỗi nguồn chạy trong tiến trình riêng do một Windows Service **FileSyncClient_<mã nguồn>** quản lý. Các nguồn có cấu hình và SID riêng. Log và WAL từng nguồn nằm trong **%ProgramData%\FileSyncClient\Workers**. Service tự khởi động cùng Windows. Recovery thử khởi động lại tiến trình gặp sự cố sau 60 giây, tối đa hai lần trong kỳ đếm lỗi.

## Điều khiển

- Bấm tên **Watch folder** để mở cửa sổ chi tiết FileClient của đúng nguồn. Cửa sổ này dùng service hiện tại để Start hoặc Stop bằng mật khẩu và hiển thị log của nguồn nếu tài khoản Windows có quyền đọc. Đóng cửa sổ chi tiết vẫn để service tiếp tục đồng bộ.

- **Stop selected…** dừng các service đã đánh dấu. **Stop all…** dừng tất cả nguồn đang bật. Mỗi thao tác hỏi mật khẩu một lần và hoàn tất WAL từng nguồn.
- **Exit Control** đóng cửa sổ quản lý và biểu tượng khay. Các service tiếp tục đồng bộ. **Hide** thu cửa sổ về khay.
- **Start selected…** bật lại các nguồn đã chọn. Nếu Windows Service đã dừng, mở Control bằng quyền quản trị để khởi động lại. Nguồn từng dừng bằng lệnh trong Control giữ trạng thái dừng đồng bộ sau khi khởi động Windows.

## Chuyển từ service quản lý chung cũ

1. Dùng **Exit service** trong Control cũ và chờ **FileSyncClient** ở trạng thái **Stopped**. Giữ đăng ký service và thư mục **%ProgramData%\FileSyncClient\Sources** đến khi chuyển hết nguồn.
2. Đóng Control cũ. Dùng quyền quản trị để thay **FileClientControl.exe** trong Program Files bằng bản sao của **FileClient.exe** từ gói mới, giữ tên **FileClientControl.exe**.
3. Mở **FileClient.exe** mới từ từng thư mục dữ liệu. Bộ cài dùng cấu hình nguồn cũ nếu khớp, sao chép WAL, giữ bản gốc và vô hiệu hóa khởi động service cũ để tránh chạy trùng.
4. Kiểm tra mỗi nguồn trước khi dọn đăng ký service cũ. Nếu đang dùng bản service đơn nguồn trước đó với EXE ngoài Program Files, xử lý WAL bản đó trước khi gỡ đăng ký.

## Cập nhật phần mềm

### Từ FileServer

1. Trên PC đích, dùng **Stop all** trong FileClientControl và đợi các service FileSync dừng.
2. Trên Server, mở **Copy Client EXE**, chọn PC, chọn `FileClient.exe` của bản mới và bấm **Copy Selected**. Server dùng quyền quản trị qua Windows share `C$` để ghi đè `C:\Program Files\FileSyncClient\FileClient.exe`. Cột **Status** hiển thị kết quả từng PC.
3. Dùng **Start selected** trong FileClientControl để bật lại các nguồn cần đồng bộ.

### Từ FileClientControl trên PC Client

1. Nếu đang dùng giao diện Control bản cũ, chọn **Exit Control**. Dùng quyền quản trị để chép `FileClient.exe` trong gói phát hành thành `C:\Program Files\FileSyncClient\FileClientControl.exe`, rồi mở lại Control.
2. Dùng **Stop selected** hoặc **Stop all** và đợi các nguồn cần cập nhật dừng. Chọn **Copy to Folders...** để ghi đè `FileClient.exe` hiện có trong các Watch folder đã dừng. Hộp thoại báo kết quả từng thư mục gặp lỗi.
3. Để cập nhật EXE chạy service trong Program Files, dừng tất cả nguồn và chọn **Copy Installed EXE...**. Sau khi cập nhật, dùng **Start selected** để bật các nguồn cần đồng bộ.

Hai nút chấp nhận bản phát hành x64 đã đổi tên. Tệp thay thế trong mỗi thư mục vẫn mang tên `FileClient.exe`.

Build **FileSync.sln** với **Release | x64** để tạo `FileClient.exe` và `FileServer.exe`. Hai tệp này nằm trong thư mục `Release-x64` của gói phát hành.

## Tệp bị xóa ở nguồn

Cập nhật cả Client và Server để dùng đầy đủ luồng bỏ qua mới. Server ghi **SOURCE_DELETED_SKIP** khi nhận được thông tin tệp đã biến mất trước hoặc trong khi truyền. Với tệp truyền dở, Server bỏ bản tạm của lượt truyền đó và tiếp tục xử lý các mục còn chờ. Các bản đã đồng bộ hoàn tất tiếp tục được xử lý theo chính sách lưu lịch sử hiện có.

## Chỉ giữ bản mới nhất cho Server trung gian

Trên Server cuối, nhấp chuột phải vào dòng Client mang IP của Server trung gian và đánh dấu **Keep latest only for this relay IP**. FileServer lưu lựa chọn theo IP kết nối và áp dụng cho mọi Watch folder gửi từ IP đó. Các phiên đang dùng chế độ cũ kết nối lại để áp dụng lựa chọn.

Với nguồn đã đánh dấu, FileServer so sánh SHA-256 ở đúng đường dẫn file nhận được. Nội dung trùng được bỏ qua. Khi nội dung khác, FileServer xác minh bản mới rồi thay file tại đường dẫn đó. Một yêu cầu xóa từ nguồn trung gian giữ bản đã xác minh gần nhất cho đến khi có bản thay thế. Việc bật chế độ này giữ lại các bản đánh số đã lưu. Tên đầu vào có sẵn `(1)` vẫn được xử lý theo đúng đường dẫn nhận được.

## Trạng thái và xuất danh sách Client trên Server

- **Status / Offline since** hiển thị thời điểm Server ghi nhận mất kết nối theo giờ địa phương của Server. Dòng lịch sử chưa có dữ liệu thời điểm sẽ hiển thị **Offline (unknown)**.
- Đánh dấu từng thư mục Client hoặc dùng **Select all**, sau đó chọn **Export CSV…**. Tệp CSV gồm IP, HostKey, thư mục nguồn, trạng thái hoặc thời điểm mất kết nối, và số tệp đã thực sự sao chép trong phiên hiện tại hoặc phiên đã kết thúc gần nhất.
- Tệp có trạng thái **Unchanged** không tính vào số tệp đã sao chép. Với dòng lịch sử chưa có số liệu, ô số tệp trong CSV để trống.

## Loại trừ thư mục và tệp

- FileSync tự bỏ qua thư mục con có tên chứa `_ME` hoặc `.collector` ở mọi cấp trong Watch folder. Quy tắc áp dụng cho toàn bộ nội dung bên trong và không phân biệt chữ hoa, chữ thường.
- Bật **Exclude folders** để bỏ các thư mục trùng tên ở mọi cấp bên dưới thư mục nguồn, ví dụ **Temp, Cache**. Bật **Exclude files** để bỏ tệp theo tên đầy đủ gồm đuôi tệp, ví dụ **draft.txt, backup.zip**.
- Ngăn cách các tên bằng dấu phẩy hoặc chấm phẩy. So khớp toàn bộ tên và không phân biệt chữ hoa, chữ thường. Bộ lọc loại trừ ưu tiên hơn **Selected folders** và **All (*)**.
- Dừng Server để chỉnh bộ lọc, rồi khởi động lại để áp dụng. Update Server cùng các Client trước khi bật một trong hai ô loại trừ. Server yêu cầu Client hỗ trợ bộ lọc này kết nối lại bằng bản mới khi loại trừ đang bật.
- Loại trừ ngăn đồng bộ các tệp theo quy tắc đã chọn. Các bản đã chép trước đó vẫn thuộc dữ liệu trên Server.

