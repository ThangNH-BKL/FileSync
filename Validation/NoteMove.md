# FileSync – Xử lý khi đổi thư mục

Cột NOTE chỉ hiển thị thông tin. Xem nhật ký Folder change trong server_conn.log.

## Khi đổi vị trí

Khi phát hiện mất thư mục hoặc sai định danh, Client ngắt phiên của nguồn đó, giữ hàng đợi bền vững (WAL). Nguồn khác vẫn hoạt động. Manager hiện có tìm thư mục theo NTFS File ID trên cùng volume cho nguồn đã bật quản lý. Client kiểm tra lại định danh và .FileSyncIdentity của nguồn đã đăng ký trước khi báo vị trí. Nếu tìm được đúng thư mục, Client gửi lại toàn bộ danh sách theo bộ lọc. Server nhận xong danh sách mới (TREE_END) rồi mới cho nguồn vào hàng chờ truyền file. Việc kiểm kê không bắt buộc truyền lại các tệp vẫn khớp.

Thư mục mới tạo trùng tên, khác ổ hoặc không xác nhận được định danh sẽ không tự được nhận làm nguồn cũ. Client desktop chỉ nhớ định danh trong phiên trên ổ NTFS cục bộ hỗ trợ, không tự tìm lại sau khi di chuyển. Các lần đổi không quan sát được giữa hai lần chạy có thể không có trong log.

