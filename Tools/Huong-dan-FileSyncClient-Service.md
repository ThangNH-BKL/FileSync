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
2. Đóng Control cũ. Dùng quyền quản trị để thay **FileClientControl.exe** trong Program Files bằng **FileClient.exe** từ gói mới, giữ tên **FileClientControl.exe**.
3. Mở **FileClient.exe** mới từ từng thư mục dữ liệu. Bộ cài dùng cấu hình nguồn cũ nếu khớp, sao chép WAL, giữ bản gốc và vô hiệu hóa khởi động service cũ để tránh chạy trùng.
4. Kiểm tra mỗi nguồn trước khi dọn đăng ký service cũ. Nếu đang dùng bản service đơn nguồn trước đó với EXE ngoài Program Files, xử lý WAL bản đó trước khi gỡ đăng ký.

## Cập nhật phần mềm

**Copy Client EXE** trên Server dành cho Client cũ chạy từ thư mục nguồn. Các nguồn qua service hiển thị **MANAGED SERVICE**. Cập nhật bộ chạy service trên máy Client bằng cách dùng **Stop all**, chờ tất cả Windows Service dừng, rồi thay **FileClient.exe** trong Program Files bằng bản đã xác minh. Dùng **Exit Control** để thay **FileClientControl.exe** riêng. Sau đó mở lại Control và dùng **Start selected**.

## Tệp bị xóa ở nguồn

Cập nhật cả Client và Server để dùng đầy đủ luồng bỏ qua mới. Server ghi **SOURCE_DELETED_SKIP** khi nhận được thông tin tệp đã biến mất trước hoặc trong khi truyền. Với tệp truyền dở, Server bỏ bản tạm của lượt truyền đó và tiếp tục xử lý các mục còn chờ. Các bản đã đồng bộ hoàn tất tiếp tục được xử lý theo chính sách lưu lịch sử hiện có.

## Trạng thái và xuất danh sách Client trên Server

- **Status / Offline since** hiển thị thời điểm Server ghi nhận mất kết nối theo giờ địa phương của Server. Dòng lịch sử chưa có dữ liệu thời điểm sẽ hiển thị **Offline (unknown)**.
- Đánh dấu từng thư mục Client hoặc dùng **Select all**, sau đó chọn **Export CSV…**. Tệp CSV gồm IP, HostKey, thư mục nguồn, trạng thái hoặc thời điểm mất kết nối, và số tệp đã thực sự sao chép trong phiên hiện tại hoặc phiên đã kết thúc gần nhất.
- Tệp có trạng thái **Unchanged** không tính vào số tệp đã sao chép. Với dòng lịch sử chưa có số liệu, ô số tệp trong CSV để trống.

## Loại trừ thư mục và tệp

- Bật **Exclude folders** để bỏ các thư mục trùng tên ở mọi cấp bên dưới thư mục nguồn, ví dụ **Temp, Cache**. Bật **Exclude files** để bỏ tệp theo tên đầy đủ gồm đuôi tệp, ví dụ **draft.txt, backup.zip**.
- Ngăn cách các tên bằng dấu phẩy hoặc chấm phẩy. So khớp toàn bộ tên và không phân biệt chữ hoa, chữ thường. Bộ lọc loại trừ ưu tiên hơn **Selected folders** và **All (*)**.
- Dừng Server để chỉnh bộ lọc, rồi khởi động lại để áp dụng. Update Server cùng các Client trước khi bật một trong hai ô loại trừ. Server yêu cầu Client hỗ trợ bộ lọc này kết nối lại bằng bản mới khi loại trừ đang bật.
- Loại trừ ngăn đồng bộ các tệp theo quy tắc đã chọn. Các bản đã chép trước đó vẫn thuộc dữ liệu trên Server.

