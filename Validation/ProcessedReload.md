# FileSync x64 — Processed khi đổi đường dẫn

## Cài bản cập nhật

1. Dừng Server an toàn, sao lưu EXE hiện tại và thay bằng Server\FileServer.exe. Mở lại Server với kho và cấu hình đang sử dụng. Giữ nguyên .fsync_state, dữ liệu và lịch sử.
2. Trên Client, xác định EXE mà service thực sự chạy. Dừng an toàn các service đang dùng EXE đó, sao lưu EXE cũ, thay đúng phiên bản rồi bật lại các service trước đó đang chạy. Không cần xóa service, đăng ký lại, xóa WAL hay thay FileClientControl.exe.
   - Standard\FileClient.exe dùng cho Client chuẩn, kể cả worker dùng chung trong Program Files\FileSyncClient.
   - Standard\FileClient_Zline.exe dùng cho điểm khởi chạy Zline. Giữ đúng tên file để giữ chế độ Zline.
   - FolderService\FileClient.exe chỉ dùng cho bản đăng ký service trực tiếp tại thư mục dữ liệu.
3. Server mới ngừng ghi các dòng bỏ qua file đã mất và hiển thị tiến độ theo lần kiểm kê. Cần cập nhật Client để tự yêu cầu kiểm kê sau khi đổi tên thư mục con đang theo dõi. Chỉ thay EXE khởi chạy trong thư mục dữ liệu sẽ không cập nhật worker nằm trong Program Files.

## Cách đọc kết quả

- Processed hiển thị số file đã xác nhận / tổng số file cần đồng bộ. Cột TOTAL / COPIED trên từng dòng vẫn theo thứ tự tổng / đã xác nhận.
- Khi kết nối, kể cả sau khi di chuyển thư mục gốc và khi quay về, Client gửi danh sách hiện tại theo bộ lọc. Server hiện Loading... cho tới khi nhận TREE_END. Mỗi phiên dùng bộ đếm mới. File sửa nhiều lần vẫn là một đường dẫn. Dấu + báo danh sách còn có thể thay đổi khi xử lý sự kiện.
- Mỗi nguồn ONLINE đóng góp các file của phiên hiện hành. Mỗi nguồn OFF độc lập chỉ đóng góp số file đã xác nhận vào cả hai vế. Không gộp các nguồn chỉ vì cùng IP. Ví dụ nguồn hiện hành 2/6 cộng với nguồn OFF có 10 file đã xác nhận cho kết quả chung 12/16.
- Khi có thông báo đổi tên thư mục con, Client yêu cầu đối chiếu toàn bộ qua cơ chế kết nối lại có sẵn. Thao tác này có thể làm trạng thái OFF xuất hiện ngắn. Nếu đổi liên tiếp, hàng đợi bền vững có thể phải chờ xả việc và khoảng giới hạn 5 phút giữa các lần đối chiếu. Khi có báo cáo chờ đối chiếu, giao diện ẩn số tạm. Không phát lệnh xóa giả cho các file con.
- Khi đã có số liệu hoàn chỉnh, kiểm kê kho OFF không được cộng thêm bản lưu cũ vượt số file Client xác nhận. Kết quả thấp hơn từ kiểm kê vẫn phản ánh số lượng còn lưu. Nếu nguồn đã di chuyển nhưng chưa gửi đủ danh sách và không có kết quả hợp lệ, cần đợi nguồn kết nối lại. Chỉ đếm kho vật lý không thể xác định chính xác từng file còn tồn tại trên Client OFF khi kho có cả file lịch sử.
- Ngừng ghi SOURCE_DELETED_SKIP trước khi gửi, lúc chờ và khi đang truyền. Không tạo dòng SOURCE_DELETE_OBSERVED hoặc SOURCE_DELETE_SKIP. Không xóa log cũ. Vẫn xử lý lượt bỏ qua, lưu Client_DL theo chính sách hiện có, báo lỗi dọn file tạm nếu có và ghi lịch sử đổi thư mục.
- Không thay đổi giao thức, kiểm tra nội dung, quy tắc lưu trữ hay thời hạn Retention.

## Kiểm thử

Đã thử trên Windows x64, loopback với dữ liệu tạm và giao diện thử nghiệm riêng. Chưa cài lên máy sản xuất hoặc thử trên Windows 7. Kết quả trong thư mục Results của gói mã nguồn.

- ReturnLab với Fast unchanged và Retention bật, chuyển A → A\TEST → A\TEST\TEST1 → A, kiểm tra 6/6 → 2/2 → 4/4 → 1/1 → 0/0, đối chiếu nội dung và lịch sử. Đổi tên thư mục con đang chạy vẫn 3/3. Đối chứng CompareRename dùng Watcher.cpp của bản FolderReturn với cùng Server thử nghiệm và tái hiện 6/6 cho 3 file.
- RunParallel gồm 135 bài và 90.992 phép kiểm tra. Có kiểm tra bỏ qua file bị xóa trước khi truyền, trong khi truyền, tiếp tục chuyển file kế tiếp và tạo lại file.
- HostUi, CheckHostReport, UniqueLab, MoveLab, InventoryLab, TimeLab, MultiSource, kiểm thử khởi động lại và tương thích hai chiều với bản trước.
- Để chạy lại, build Release x64 bằng VS 2022. Chạy Validation\MoveLab.cmd trước để tạo MoveServer.obj chỉ lắng nghe loopback, sau đó chạy ReturnLab.cmd, UniqueLab.cmd, RunParallel.cmd và các bộ kiểm tra khác trong Validation.
