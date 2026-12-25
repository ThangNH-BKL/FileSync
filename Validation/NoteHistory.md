# FileServer x64 — Lịch sử tại cột NOTE

Bản sửa giao diện dựa trên FileSync VerifiedProgress. Dừng và thoát hẳn FileServer, sao lưu EXE đang dùng, thay Server\FileServer.exe và mở lại với kho cũ. Giữ nguyên .fsync_state và cấu hình. Riêng thay đổi giao diện này không yêu cầu thay Client, Control hoặc cài lại service.

Nhấp đúp ô NOTE khi Client đang đồng bộ hoặc OFF. Hộp thoại mở ở trang lịch sử với IP, trạng thái và đường dẫn. Các lần đổi thư mục được đánh số từ 1, theo thứ tự được ghi, cũ nhất trước. Giờ hiển thị theo giờ địa phương của Server. Ví dụ

    1: 2026-12-11 15:20:30.901 [INFO] ip=192.168.0.97  Folder change [OLD] D:\A -> [NEW FOLDER] D:\A\TEST

- Older và Newer chuyển trang. Có thể chọn văn bản và nhấn Ctrl+C để sao chép.
- NOTE chỉ mở lịch sử. Để xem lỗi, nhấp chuột phải vào một dòng Client và chọn Client diagnostics. Với dòng chỉ có chẩn đoán, nhấp chuột phải để xem trực tiếp.
- Dữ liệu hiển thị tại thời điểm mở. Đóng và mở lại để cập nhật.
- Nếu chưa ghi nhận thay đổi hoặc file lịch sử đã mất, Server không suy đoán đường dẫn từ báo cáo lỗi. Dòng chỉ có thông tin chẩn đoán và chưa xác nhận nguồn sẽ có thông báo riêng. Lỗi đọc lịch sử và bản ghi sai định dạng cũng được báo riêng.
- File *.binding.paths.log thuộc .fsync_state lưu lịch sử. Giao diện không thể khôi phục các bản ghi đã xóa. Nếu dùng Client cũ, chỉ các thay đổi đã được ghi nhận trên Server mới hiển thị được.

Đã thử trên Windows x64 với MFC dùng dữ liệu riêng. Xem thư mục Results trong gói mã nguồn. Chưa triển khai lên máy vận hành.
