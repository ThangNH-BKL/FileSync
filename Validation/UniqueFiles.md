# FileSync Server x64 – đếm file duy nhất

## Cập nhật

1. Dừng FileServer bằng giao diện và sao lưu FileServer.exe cũ.
2. Thay FileServer.exe bằng bản trong thư mục Server. Giữ nguyên kho dữ liệu, .fsync_state, cấu hình, token và cổng.
3. Mở lại Server bằng tài khoản Windows và thư mục lưu trữ đang dùng. Chờ Client kết nối lại và kiểm kê xong.
4. Nếu dùng hai chặng và cần số liệu mới trên cả hai, cập nhật FileServer.exe ở cả hai máy. Không cần cài lại service, thay FileClient.exe hoặc FileClientControl.exe. Mỗi Server tính riêng các nguồn kết nối trực tiếp đến nó.

## Cách đọc

- Processed hiển thị **đã xác nhận / tổng số file**. Cột TOTAL / COPIED trên từng dòng và trong Excel, CSV hiển thị theo thứ tự **tổng số / đã xác nhận**.
- Mỗi HostKey có danh sách riêng. Tên được so sánh theo đường dẫn tương đối, bỏ khác biệt hoa thường và dấu phân cách Windows. Hai thư mục nguồn riêng có file cùng tên vẫn tính hai file. Hai đường dẫn khác nhau trỏ đến cùng nội dung cũng tính riêng.
- Khi Server nhận thay đổi, file đang chờ được xác nhận lại. Nếu có 1.000 file đã xong và sửa lặp lại một file, Processed về 999 / 1.000 rồi trở lại 1.000 / 1.000 khi bản mới được xác nhận. Sự kiện đến nhanh có thể hoàn tất giữa hai lần làm mới giao diện.
- Chỉ tính một lần sau khi đối chiếu thành công và gửi xác nhận. Xác nhận cũ không chốt lần chỉnh sửa mới đã nhận. Các lượt Updated, Unchanged và Skipped trong Live ops vẫn là thống kê hoạt động trực tuyến.
- Khi nhận sự kiện xóa đúng phiên bản, Server bỏ đường dẫn đó khỏi danh sách hiện hành. Đổi tên hoặc xóa rồi tạo lại được tính theo đường dẫn hiện tại. Các bản lưu phía Server như Client_DL không cộng thêm. File bị bỏ qua theo chính sách Retention vẫn thuộc tổng kiểm kê nếu Client khai báo và chưa được xác nhận trong phiên này.
- Dấu + cho biết danh sách còn có thể thay đổi. Khi kết nối lại, Server kiểm kê từ đầu, thay số liệu phiên trước. Không cộng dồn các lần kết nối. Bảng lưu lại số liệu cuối của nguồn OFF, Processed chỉ cộng phần đã xác nhận vào cả tử và mẫu. Ví dụ nguồn ONLINE đã xong 850/1.000 và nguồn OFF đã xong 450/500 cho kết quả 1.300/1.450.
- Số lượt trong lịch sử OFF cũ không xác định được chính xác bao nhiêu file khác nhau. Bản mới giữ thời gian OFF và hiển thị -- / -- cùng thông báo OFF folders awaiting counts cho tới khi nguồn kết nối lại và được kiểm kê. Lịch sử mới lưu riêng theo thư mục Server và HostKey. Nguồn đang OFF không thể cung cấp thay đổi phát sinh khi mất kết nối.

## Giới hạn và kiểm tra

Bộ đếm sử dụng chỉ mục tạm cho từng phiên. Bộ nhớ đệm giữ tối đa 24 trang, mỗi trang có kích thước tuần tự hóa 16 KiB. RAM thực tế còn có chi phí chuỗi và cấu trúc C++. Khi vượt bộ nhớ đệm, Server dùng thêm I/O trong .fsync_state/inventory_spool và tự dọn tệp .counts khi đóng. Nếu chỉ mục lỗi, Server ghi cảnh báo và không dùng chỉ mục đó để quyết định truyền, bỏ qua hay xóa dữ liệu. Phiên mới xây lại từ kiểm kê. Processed phản ánh những sự kiện và xác nhận Server đã nhận, không thay thế việc kiểm toán nội dung ổ đĩa khi file đích bị tác động bên ngoài.

Đã kiểm tra cục bộ trên Windows x64, kết nối loopback. Chưa chạy trực tiếp trên Windows 7 hoặc hệ thống sản xuất 100 PC. Nên kiểm tra một nhóm máy trước khi triển khai rộng, nhất là khi thư mục có rất nhiều file.

Trong gói mã nguồn, xem Results để đối chiếu kết quả. Build Source/FileSync.sln bằng Visual Studio 2022, Release x64 với C++ và MFC. Chạy Source/Validation/MoveLab.cmd trước để tạo MoveServer.obj dùng cho UniqueLab.cmd, MultiSource.cmd và RunParallel.cmd. Các bài thử dùng tệp và thư mục dữ liệu mẫu. HostUi.cmd dùng giao diện MFC ẩn và tệp INI thử nghiệm riêng. CheckHostReport.py yêu cầu openpyxl. Chạy RestartLab/Build.cmd normal relay limits baseline để thử khởi động lại. Các dòng state trong nhật ký RestartLab là số lượt thô, mỗi lần PASS còn yêu cầu số file duy nhất đúng bằng số đường dẫn kỳ vọng và dữ liệu đúng từng byte.
