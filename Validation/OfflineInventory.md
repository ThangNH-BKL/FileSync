# FileSync Server x64 – phục hồi Processed cho nguồn OFF

## Cập nhật

Dừng Server bằng giao diện, sao lưu EXE cũ rồi thay Server/FileServer.exe. Dùng lại đúng tài khoản Windows và thư mục ServerRoot. Giữ nguyên dữ liệu, .fsync_state, cấu hình, Client và service. Với hệ thống hai chặng, mỗi Server thống kê riêng các nguồn trực tiếp của nó. Chỉ thay EXE ở Server cần tính năng mới.

## Vận hành

Khi Server đang chạy, Client Folder OFF chưa có số liệu riêng theo file được xếp hàng tự động. Để kiểm kê thủ công, đánh dấu các dòng cần kiểm tra và bấm **Rebuild Processed** ở phía trên Export. Nếu không đánh dấu dòng nào, ứng dụng chọn tất cả các nguồn OFF đang hiển thị. Nguồn ONLINE và dòng chẩn đoán được bỏ qua. Nút này không gửi lệnh đồng bộ, xóa file hoặc gọi Retention.

| NOTE | Ý nghĩa |
|---|---|
| Inventory pending | Đang chờ đến lượt |
| Waiting for Retention | Nhường lượt cho tác vụ dọn dữ liệu định kỳ |
| Checking inventory | Đang kiểm tra ánh xạ thư mục và số liệu đã lưu |
| Counting files | Đang kiểm kê |
| Waiting for disk | Tạm dừng vì ổ đĩa bận, độ trễ cao hoặc đang đợi tải ổn định |
| Server inventory | Đã khôi phục theo dữ liệu hiện có trên Server |
| Unknown | Số mục thiếu bằng chứng hoặc không phân loại được, chưa tính vào số đã xác nhận |
| Check source binding / Check overlapping bindings | Cần kiểm tra ánh xạ nguồn trong kho. Không đoán đường dẫn |
| Folder changed / Inventory failed / Cannot read inventory | Kiểm tra đường dẫn và quyền, sau đó chọn Rebuild Processed |

Giao diện và Excel/CSV dùng cùng dữ liệu. Nếu trước đó đã có thống kê hợp lệ, yêu cầu kiểm kê thủ công giữ số liệu gần nhất cho tới khi hoàn tất. Bản kiểm kê dang dở không được công bố. Khi nhận diện Client kết nối lại, hủy kết quả kiểm kê của đúng nguồn đó, dùng số liệu từ phiên đồng bộ thực tế và không cộng trùng.

Với một nguồn OFF có 500 file nhận diện được, TOTAL / COPIED hiển thị 500 / 500 và Processed cộng 500 vào cả hai phía. Đây là số đường dẫn logic của nguồn đang có bằng chứng trên Server. Không thể biết file chưa gửi hoặc đã sửa ở Client khi máy vẫn OFF. Nếu có mục không chắc chắn, giao diện ghi Unknown và dùng dấu + cho tổng chưa đầy đủ. Việc kiểm kê không đọc nội dung để xác nhận tính toàn vẹn. Đối chiếu nội dung vẫn do đồng bộ thực hiện khi nguồn trở lại.

## Cách giảm tải

Một luồng nền ưu tiên thấp, mỗi lần một nguồn. Khi có tín hiệu ổ đĩa, các mức dưới 20%, từ 20%, từ 40% và từ 60% tương ứng trần mục tiêu 2.000, 1.000, 300 và 50 mục/giây. Từ 75% trở lên, độ trễ đọc hoặc ghi trung bình từ 40 ms, hàng đợi từ 8, hoặc có lần flush chậm từ 40 ms, phần duyệt dữ liệu sẽ chờ. Khoảng chờ sau mẫu tải cao gần nhất là 7 giây. Tốc độ thực tế có thể thấp hơn trần. Nếu không lấy được mẫu ổ đĩa, giới hạn 50 mục/giây. Khi đồng bộ hoặc xác minh đang bận, hạ trần xuống 300 hoặc 50. Thông tin ổ đĩa của volume có thể khác với chỉ số tổng của Task Manager.

Các giới hạn trên dành cho lượt kiểm kê bổ sung. Chúng không giới hạn mọi I/O của Windows, tác vụ đang đồng bộ hay Retention. Nếu đĩa liên tục bận, kiểm kê có thể chờ lâu. Không cần nhấn nút nhiều lần.

Khi Retention được bật, kiểm kê riêng nhường lượt cho Retention. Tái sử dụng tổng từ lượt quét Retention chỉ khi có đủ biên nhận hợp lệ, không có phiên bản nhập nhằng, không gặp lỗi và không có Client vừa kết nối. Khi xóa thành công, cập nhật tổng đơn giản trực tiếp hoặc kiểm kê lại đúng nguồn bị ảnh hưởng. Giữ nguyên tiêu chí thời hạn, khóa, biên nhận và chính sách No resync deleted.

## Dữ liệu và giới hạn

Chỉ dùng các thư mục đã xác nhận theo binding V8614. Bỏ qua dữ liệu nội bộ, file Client_DL và reparse point. Ưu tiên biên nhận ADS của Server, dùng thêm bản đồ phiên bản và chỉ mục baseline V7 ở chế độ đọc. Chỉ dùng số trong tên để suy ra phiên bản khi có metadata khớp. Các kho rất cũ, file chép thủ công hoặc thiếu metadata có thể để lại mục Unknown. Không suy diễn nội dung file từ tên hay kích thước. Đã sửa kiểm tra đường dẫn đích khi thêm hậu tố Client_DL khiến tên đầy đủ vượt giới hạn MAX_PATH trong tình huống thử nghiệm.

Kết quả hoàn chỉnh được lưu theo ServerRoot, tài khoản và HostKey khi dừng Server bình thường. Khi mở lại, kiểm tra phiên lưu, checksum, binding, định danh và thời gian của thư mục gốc. Nếu ứng dụng dừng bất thường hoặc bản lưu hỏng, kiểm kê lại. Thay đổi thủ công sâu trong thư mục con khi phần mềm đóng có thể không đổi thời gian thư mục gốc. Hãy dùng Rebuild Processed cho nguồn đó sau khi di chuyển hoặc xóa dữ liệu ngoài phần mềm. Không sửa hay xóa .fsync_state để đặt lại thống kê.

## Kiểm thử

Trong gói mã nguồn, mở Source/FileSync.sln bằng Visual Studio 2022 với C++ và MFC, cấu hình Release x64. Kết quả lần chạy nằm trong Results. Chạy Source/Validation/MoveLab.cmd trước để tạo MoveServer.obj, tiếp đến InventoryLab.cmd, UniqueLab.cmd, MultiSource.cmd và RunParallel.cmd. Các bài bổ sung gồm TimeLab.cmd, HostUi.cmd, CheckHostReport.py (openpyxl), RestartLab/Build.cmd normal relay limits baseline. Các bài này tạo dữ liệu mẫu. InventoryLab dùng một số mẫu tải giả lập để kiểm tra chính xác chuyển ngưỡng, kết hợp đọc ghi NTFS, Retention và truyền loopback thật. HostUi dùng tệp INI riêng và mô phỏng lần đóng không sạch bằng trạng thái RUNNING. Chưa thử cắt điện vật lý, Windows 7 hoặc mạng sản xuất 100 máy. Nên theo dõi trên một Server với tải điển hình trước khi áp dụng rộng.
