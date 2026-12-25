# FileSync VerifiedProgress x64

Bản cập nhật từ ProcessedReload. Hướng dẫn này thay thế các mô tả cũ về cách cộng số liệu OFF và lịch sử đổi thư mục.

## Cập nhật

1. Thử trước với một nhóm nhỏ. Sao lưu EXE và cấu hình. Dừng an toàn rồi thay FileServer.exe trên Server cuối và Server trung gian. Giữ nguyên dữ liệu, .fsync_state, lịch sử, cấu hình Retention và IP đã chọn Latest only.
2. Dừng an toàn các service liên quan. Thay đúng EXE mà service dùng, sau đó khởi động lại các service trước đó đang chạy. Cập nhật cả Client gốc và Client chuyển tiếp. Không cần xóa service hoặc WAL. Nếu dùng chung worker trong Program Files, cần thay worker đó. Chỉ thay launcher ở thư mục dữ liệu chưa đủ.
3. Standard/FileClient.exe là bản chuẩn. Giữ tên Standard/FileClient_Zline.exe cho chế độ Zline. FolderService/FileClient.exe dành riêng cho bản đăng ký tại thư mục dữ liệu. Không cần thay FileClientControl.exe cho các thay đổi này.
4. Ưu tiên cho Client gốc đối chiếu xong trước khi bật chuyển tiếp nếu kho trung gian từng có giờ sai. Sau đó kiểm tra các nguồn đã hoàn tất, số liệu, NOTE, nội dung và thời gian UTC trên hai chặng. Giữ bản cũ để có thể dừng và khôi phục đúng EXE khi cần. Không xóa kho để xử lý một lỗi hiển thị.

## 13 nội dung

1. Khi bật No resync deleted, Server chỉ bỏ qua bản đã mất khi khớp đường dẫn đích, ID, kích thước và SHA-256 của lần xác nhận gần nhất. Nếu ID giữ nguyên nhưng dữ liệu tăng, thay đổi cùng độ dài hoặc trở về phiên bản cũ hơn, Server nhận lại nội dung. Khi thiếu bằng chứng cũ hoặc gặp Client chưa hỗ trợ xác nhận mới, Server ưu tiên nhận lại. Bản nâng cấp có thể tốn thêm dung lượng và băng thông ở lần đầu.
2. Khi chỉ đổi giờ tạo, đối chiếu tham chiếu tệp và SHA-256 trước khi gắn lại ID của tệp chính. Vẫn giữ quy tắc phân biệt file bị xóa rồi tạo mới. Không tự động gộp hoặc xóa các bản đánh số đã tồn tại.
3. Đối chiếu Date created và Date modified ở độ chính xác FILETIME trên NTFS qua hai chặng. Fast unchanged giữ kiểm tra nội dung và sửa giờ khác sau khi kết nối lại. Việc sửa riêng timestamp giữ mốc nhận hợp lệ trong ADS. Không đổi thời hạn Retention.
4. Nhấp đúp NOTE để xem từng bước liên tiếp, cũ nhất trước, đánh số liên tục và có mili giây. Ví dụ

   `1: 2026-12-11 15:20:30.901 [INFO] ip=192.168.0.97  Folder change [OLD] D:\A -> [NEW FOLDER] D:\A\TEST`

5. Client được quản lý bằng ID thư mục và WAL lưu những vị trí quan sát được cả khi chưa kết nối. Khi hai đầu hỗ trợ, các thay đổi được gửi theo thứ tự, xác nhận sau khi Server lưu. Cùng một đường dẫn không tạo thêm dòng khi kết nối lại. Không thể dựng lại đường dẫn trung gian nếu không có tiến trình nào ghi nhận. Hàng đợi lịch sử giới hạn 4 MiB mỗi nguồn, lỗi lưu sẽ báo cảnh báo và đồng bộ file vẫn tiếp tục.
6. Processed cộng số file đã xác nhận trên Server / tổng số thuộc danh sách cần đồng bộ. Nguồn OFF đã biết 80/100 vẫn đóng góp 80/100. Nguồn OFF có 0/20 vẫn tính 20. Nguồn cũ chưa từng có danh sách chỉ kiểm kê được những gì còn trên Server. Không thể suy ra số chưa từng gửi. Cột TOTAL / COPIED vẫn ghi tổng trước.
7. Khi nhận đường dẫn mới, loại cả tử và mẫu cũ trong lúc đếm. Nhận đủ danh sách rồi đưa tổng mới vào. Các bản lưu lịch sử không làm tăng tổng của đường dẫn mới.
8. Kiểm kê mới dùng bộ đếm riêng. Chạy lại quy trình so sánh đầy đủ, bao gồm sửa file thiếu hoặc sai nội dung. File sửa nhiều lần vẫn chỉ tính một lần trong mỗi nguồn.
9. Khi chuyển thư mục con ra ngoài vùng theo dõi hoặc đổi tên qua bộ lọc, yêu cầu đối chiếu lại. Không phát lệnh xóa giả cho các tệp con. Việc đối chiếu có thể hiện OFF ngắn và chờ hàng đợi xử lý xong. Giữ giới hạn 5 phút giữa các lần đối chiếu tự động dùng WAL.
10. Retention xóa bản đã xác nhận khi Client ONLINE sẽ giảm số đã đồng bộ và giữ mẫu số nếu nguồn vẫn còn tệp. Bản đánh số được đối chiếu theo số phiên bản. Khi OFF, số đã xác nhận có thể giảm sau kiểm kê. Nếu thiếu bản trên Server sau khi hết việc, NOTE cho biết số thiếu. DONE chỉ cho biết hàng đợi đã xử lý xong, gồm cả các file bỏ qua theo chính sách.
11. Khi một nguồn đang đếm lại, các nguồn khác vẫn đóng góp số liệu. Dấu + chỉ tổng tạm thời. Giao diện hiển thị số nguồn đang đếm lại.
12. Xác nhận cũ không được cộng cho lần sửa mới hay danh sách mới. Xác nhận bỏ qua không được tính là bản sao thành công. Giới hạn xác nhận WAL theo mốc sự kiện đã gửi.
13. Bộ đếm giữ trang chỉ mục trong RAM khi tải bộ nhớ dưới 80% và còn ít nhất 512 MiB. Mỗi nguồn được mượn tối đa 768 trang 16 KiB, tổng tối đa 3.072 trang mượn trên tiến trình, chưa gồm cấu trúc quản lý. Khi cần, dùng tệp tạm. Chỉ mục nội dung lưu riêng dưới .fsync_state/latest_content_v1 và không ghi thêm bản ghi nếu bằng chứng giống hệt. Giữ cơ chế kiểm kê OFF tuần tự, ưu tiên đồng bộ và tạm dừng khi ổ bận.

## Giới hạn và kiểm thử

Theo yêu cầu, giữ nguyên Retention 7 ngày ở Server trung gian. Không bổ sung điều kiện chờ Server cuối xác nhận. Cần theo dõi độ trễ chuyển tiếp. Không thể khôi phục file đã bị xóa hết trước khi có bản sao. Nếu chuyển tiếp chạy trước khi Client gốc sửa timestamp bị sai ở kho trung gian, giờ sai có thể xuất hiện tạm thời trên Server cuối.

Thử nghiệm trên Windows x64 với thư mục tạm, TCP loopback và giao diện thử riêng. Chưa đo trên máy sản xuất, Windows 7 hay 100 PC vật lý. Tỷ lệ Disk trong Task Manager phụ thuộc ổ, dữ liệu, số phiên và tác vụ khác. Không có cam kết Disk luôn dưới 100%.

- RunParallel kiểm tra 135 ca. RestartLab kiểm tra ngắt giữa chừng, khởi động lại, file thiếu, sai nội dung và ngưỡng 32 MiB. MultiSource so từng byte trên 12 nguồn, 3.000 file mỗi vòng, 6 vòng.
- Proof1, Proof2, Proof3 kiểm tra di chuyển thư mục con, xóa do Retention, cập nhật cùng ID, thay đổi cùng kích thước, quay lại nội dung cũ và thời gian qua hai chặng. ProofIndex kiểm tra ghi lại nhật ký, gộp chỉ mục và khởi động lại.
- ReturnLab và MoveLab kiểm tra đổi và quay về đường dẫn cũ, bí danh 8.3, lần đổi khi mất mạng, giữ HostKey và nội dung. HostUi kiểm tra cả 1.700 dòng lịch sử, NOTE, hiển thị và xuất báo cáo.
- CacheLab mô phỏng điều kiện còn dư RAM cho 60.000 đường dẫn và 3.000 sửa đổi ngẫu nhiên. Có 8.709 lần ghi trang chỉ mục khi giới hạn cache gốc và 0 lần khi cấp thêm RAM. UniqueLab dùng trạng thái RAM thực trong lúc chạy nhiều bài song song, ghi 8.058 trang. Các số này chỉ đo chỉ mục thống kê, không đo phần trăm Disk hay lượng ghi dữ liệu gốc.
- Gói mã nguồn có kết quả trong Results. Build Release x64 với Visual Studio 2022. Chạy Validation/MoveLab.cmd trước các bài phụ thuộc MoveServer.obj. Chạy các tệp .cmd của từng bài trong Validation. Dùng RestartLab/Build.cmd normal relay limits baseline cho kiểm thử khởi động lại.
