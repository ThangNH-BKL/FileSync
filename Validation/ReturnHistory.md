# FileSync x64 – Lịch sử đổi thư mục và quay về gốc

## Cập nhật

1. Dừng Server bằng giao diện, sao lưu EXE đang dùng rồi thay bằng Server\FileServer.exe. Dùng đúng thư mục lưu trữ và cấu hình cũ. Không xóa .fsync_state.
2. Để chuẩn hóa tên Windows 8.3, cập nhật FileClient.exe đang thực sự chạy trên máy nguồn. Dừng an toàn các service dùng chung EXE trước khi thay. Sau khi thay chỉ bật lại các service trước đó đang chạy. Không cần xóa service, thay token, đặt lại WAL hay đổi thư mục theo dõi.
   - Standard\FileClient.exe dành cho chương trình tiêu chuẩn, bao gồm worker trong Program Files\FileSyncClient. Standard\FileClient_Zline.exe dành cho điểm khởi chạy Zline. Giữ đúng tên EXE khi triển khai.
   - FolderService\FileClient.exe chỉ dành cho bản đăng ký service trực tiếp tại thư mục dữ liệu.
   - Không cần thay FileClientControl.exe cho thay đổi này. Chỉ thay file khởi chạy trong thư mục dữ liệu sẽ không cập nhật một service đang dùng EXE trong Program Files.
3. Nếu chỉ cập nhật Server, các Client tương thích vẫn đồng bộ. Chức năng so sánh tên 8.3 với đường dẫn đầy đủ và ID thư mục được thực hiện trên Client đã cập nhật, vì đường dẫn đó thuộc ổ đĩa trên máy nguồn.

## Đọc lịch sử

Nhấp đúp NOTE của nguồn có lịch sử, kể cả khi OFF. Xem các dòng theo thứ tự Server tiếp nhận, từ cũ đến mới. Newer xem trang kế, Older quay lại. Thời điểm đến mili giây là lúc Server phát hiện đường dẫn do Client báo khi kết nối. Khi Client không kết nối, Server không thể ghi nhận những bước di chuyển trung gian mà Client chưa báo.

Ví dụ cùng một nguồn đã đăng ký tại D:\A

```text
1: 2026-12-11 15:20:30.901 [INFO] ip=192.168.0.97  Folder change [OLD] D:\A -> [NEW FOLDER] D:\A\TEST
2: 2026-12-12 08:15:10.125 [INFO] ip=192.168.0.97  Folder change [OLD] D:\A -> [NEW FOLDER] D:\A\TEST\TEST1
3: 2026-12-13 09:30:15.123 [INFO] ip=192.168.0.97  Folder change [OLD] D:\A\TEST\TEST1 -> [NEW FOLDER] D:\A
```

Trong server_conn.log không có số thứ tự. Khi trở về, NOTE hiển thị “Đã trở về thư mục gốc”. Lịch sử từng bước vẫn được lưu riêng theo HostKey ở dạng UTC. Không viết lại dòng log cũ. Khi đổi múi giờ Windows, lịch sử hiển thị theo múi giờ Server lúc mở.

Theo dõi yêu cầu Client được quản lý có đường dẫn đăng ký ổn định, ID thư mục và hỗ trợ gửi vị trí. Nếu Windows không cho đọc tên dài hoặc không xác minh được bí danh, phần báo vị trí dùng cách viết Client cung cấp. Với các nguồn đã di chuyển và lưu tên rút gọn từ phiên bản cũ, lần đầu báo tên đầy đủ sau nâng cấp có thể tạo thêm một dòng. Đường dẫn hiển thị không quyết định đích đồng bộ.

## Kiểm thử

Gói mã nguồn chứa Results và các bài thử trong Source\Validation. Dùng Visual Studio 2022 có C++ và MFC để build Source\FileSync.sln, Release x64. Chạy MoveLab.cmd trước để tạo MoveServer.obj, sau đó ReturnLab.cmd, RunParallel.cmd, InventoryLab.cmd, MultiSource.cmd và UniqueLab.cmd. Các bài bổ sung gồm TimeLab.cmd, HostUi.cmd, CheckHostReport.py và RestartLab\Build.cmd normal relay limits baseline.

ReturnLab tạo thư mục tạm riêng để di chuyển, đối chiếu nội dung từng byte, HostKey, số đếm, chuỗi đường dẫn và dấu thời gian. HostUi dùng MFC với cấu hình thử nghiệm riêng. Đã thử trên Windows x64 bằng loopback. Chưa triển khai lên máy sản xuất hoặc chạy trực tiếp trên Windows 7.
