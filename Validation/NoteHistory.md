# FileServer x64 – Căn trái cột IP và bỏ hộp thoại NOTE

Đóng FileServer theo cách thông thường, sao lưu EXE hiện tại, thay FileServer.exe rồi mở lại với đúng kho cũ. Giữ cấu hình, dữ liệu và .fsync_state. Bản này chỉ cập nhật Server. Giữ nguyên Client, Control và service đang dùng.

- Tiêu đề IP, ô chọn nhóm và địa chỉ IP căn trái. Chọn theo nhóm IP hoặc từng Client Folder như trước.
- NOTE chỉ hiển thị trạng thái. Nhấp đúp không mở hộp thoại hay thư mục. Đã bỏ phần đọc và phân trang lịch sử của hộp thoại cùng bộ hẹn giờ. Nhấp chuột phải để xem Client diagnostics. Có thể tìm Folder change trong server_conn.log.
- Ghi nhận thay đổi nguồn, hàng đợi, Processed, kiểm tra dữ liệu, thời gian file và Retention giữ nguyên.

## Kiểm tra

Đối chiếu mã nguồn với gói FileSync-NoteMove-Source-Tests.zip. Mã chạy chỉ thay đổi trong FileServer/CFServerDlg.cpp, FileServer/FileServer.rc và FileServer/resource.h.

Build Release x64 bằng Visual Studio 2022. Kiểm tra hộp thoại MFC ẩn với dữ liệu mẫu, chọn nhóm và từng dòng, xuất Excel và CSV. Chạy TimeLab trên NTFS qua hai chặng loopback, gồm kiểm tra thời gian file, khởi động lại, Fast unchanged và Retention. Xem kết quả trong Results. Chưa triển khai lên máy vận hành.
