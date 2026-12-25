# FileSync x64 · Auto Disk Optimization

Bản phát triển từ FileServer-LeftIP. Ảnh Preview.png dùng dữ liệu minh họa. Đối chiếu SHA256SUMS.txt để nhận diện gói. Tiêu đề ứng dụng vẫn dùng số phiên bản của dự án gốc.

## Cập nhật và khôi phục

1. Chọn một máy thử và sao lưu EXE đang chạy, cấu hình cùng dữ liệu trạng thái. Đóng Server bình thường, đợi dừng xong, thay Server/FileServer.exe trên Server trung gian và Server cuối. Giữ nguyên kho và .fsync_state.
2. Chọn đúng biến thể Client. Dùng Standard/FileClient.exe cho bản thông thường, Standard/FileClient_Zline.exe cho máy Zline và FolderService/FileClient.exe cho service đã cài trực tiếp ở thư mục dữ liệu. Hai bản Standard dùng chung mã máy, tên EXE quyết định cấu hình mặc định. Không đổi tên tùy ý.
3. Ưu tiên cập nhật Client chuyển tiếp trên Server trung gian. Cập nhật các Client khác để nhận thay đổi điều tiết tốc độ gửi. Dừng an toàn các nguồn dùng chung tệp thực thi trước khi thay. Kiểm tra đường dẫn service đang chạy. Thay đúng bản tại đường dẫn đó. Giữ service, thông tin nguồn, hàng đợi WAL và .FileSyncIdentity. Không phải gỡ service hoặc thay FileClientControl chỉ vì bản này. Với nguồn đã bật Manager, dùng Check Manager rồi Enable Manager khi cần xác nhận mã băm EXE mới, sau đó bật lại các nguồn trước đó đang chạy.
4. Kiểm tra một nguồn từ đầu đến cuối trước khi mở rộng. Nếu có bất thường, dừng Server, bỏ chọn Auto Disk Optimization và Start lại để trở về điều tiết chuẩn phía Server. Các tối ưu độc lập trên Client vẫn hoạt động. Để trở lại đúng bản trước, dừng các thành phần liên quan và khôi phục các EXE đã sao lưu, không xóa trạng thái đồng bộ.

## Thiết lập

- **Auto Disk Optimization** mặc định bật. Đổi trước khi Start. Giá trị Active files đã lưu được giữ lại và dùng làm trần. Nếu trước đây để 2 vì ổ đĩa hay bận, giữ 2 cho đợt đầu, đo rồi thử 3–4. Hệ thống không tự vượt mức này. Max clients vẫn quản lý số kết nối riêng.
- **Max network (MiB/s)** đặt trần điều tiết nhận dùng chung, cho nhập 2–150. Mặc định mới 40. Mạng dùng chung 100 Mbps nên thử 8 trước. Đây là trần điều tiết nội dung, có thể có đợt ngắn vượt mức, không phải cam kết tốc độ thực. Với Auto, tốc độ khởi điểm tối đa 4 MiB/s, tăng dần theo tải và ước tính tốc độ mạng. Khi thiếu số liệu, tốc độ tự động bị hạn chế. Khi tắt Auto, cấu hình chuẩn dùng trần mặc định 10 MiB/s.
- Nếu cấu hình cũ có FILESYNC_GLOBAL_MIBPS thì bộ điều tiết nhận dùng tốc độ cố định. FILESYNC_ADAPTIVE_MAX_MIBPS cũng có thể hạ trần trong chế độ tự động. Xem dòng Global active-file limit trong server_conn.log. Khi bật Auto từ giao diện, cả hai không được nâng quá trần đã chọn.
- Để **Fast unchanged** bật. Không cần bật thử nghiệm bộ nhớ đệm hay chỉnh Registry. Không thay đổi định dạng giao thức, điều kiện Retention, thời gian file gốc hoặc cơ chế xác nhận đồng bộ.

## Cách đọc bảng

- **Active 2 / 4 Max 12** nghĩa là đang dùng 2 lượt, mức điều tiết hiện tại là 4 và trần người dùng là 12. Tác vụ đã cấp trước đó được làm xong nên số đang thực hiện có thể tạm lớn hơn mức mới khi hạ tải.
- **Disk 1** là số ổ vật lý nếu truy vấn thành công, **Volume** là số đo phân vùng dự phòng. R và W là tốc độ đọc và ghi của toàn ổ hoặc phân vùng, đơn vị MiB/s. Lat là giá trị lớn hơn giữa độ trễ trung bình đọc và ghi. Q phản ánh hàng đợi. RAM free là tỷ lệ bộ nhớ vật lý còn khả dụng. RX hiển thị tốc độ nhận nội dung qua bộ điều tiết và mức hiện hành. Dấu -- chỉ số đo chưa có.
- **SAFE** chờ đủ số liệu. **BOOST** đủ điều kiện tăng tốc. **NORMAL** tải bình thường hoặc đang chờ phục hồi. **LIMITED** hạn chế tăng. **PROTECT** hạ mạnh công việc mới và giãn nhịp đọc ghi. **OFF** tắt Auto phía Server.
- Lấy mẫu khoảng mỗi giây. Năm mẫu liên tiếp có nhu cầu và ít tải sẽ cho phép tăng một lượt. Hai mẫu tải cao sẽ giảm lượt. Nếu tải rất cao, kể cả chỉ một lần flush từ 100 ms, hạ xuống một lượt mới, sau đó có khoảng phục hồi. CPU, RAM, độ trễ, hàng đợi và độ bận đều ảnh hưởng. Các ngưỡng là thiết lập ban đầu, không bảo đảm Disk không chạm 100%.

## Phạm vi 10 cải tiến

1. Đọc số liệu vật lý theo volume của Storage root nếu xác định được đúng một ổ, nếu cần dùng LogicalDisk theo ký tự ổ. Khi không có số liệu, hiển thị SAFE và giữ mức bảo thủ.
2. Điều chỉnh số file được phép thực hiện. Đánh thức lượt đầu hàng ngay khi còn chỗ. Không chủ động hủy file đang ghi.
3. Điều phối các thao tác đọc, ghi, flush file tạm, xác minh và ghi danh sách vào hàng đợi I/O chung của Server. Không giữ lượt I/O khi chờ TCP. Các thao tác metadata, log, chương trình khác và các tiến trình độc lập không bị giới hạn tuyệt đối.
4. Điều chỉnh trần mạng theo tải ổ đĩa và tín hiệu mạng, có giới hạn người dùng.
5. Client xác định card mạng theo đường tới Server kể cả lúc không có lưu lượng khác. Giữ mục tiêu 40% tốc độ liên kết trong bộ điều tiết gửi, có dự phòng 5 MB/s khi thiếu thông tin. Bù độ trễ bộ hẹn giờ có giới hạn.
6. Gom ghi file tạm trong luồng V5. Mỗi file có tối đa 1 MiB nội dung mới chưa flush, tổng tối đa 16 MiB cho các file đang được nhận. Tính cả phần sao chép lại từ bản nền, cửa sổ tối đa 8 MiB/file và 64 MiB cộng lại, thu nhỏ khi nhận file trong lúc ổ bận. Kiểm tra thời gian chờ trong vòng xử lý phiên, flush cả khi không còn dữ liệu tiếp theo. Các mức này giới hạn số byte FileSync theo dõi, không phải toàn bộ bộ nhớ đệm của Windows.
7. Tạo chữ ký và SHA-256 cùng một lượt nếu giữ được handle chống sửa/xóa và xác nhận đúng file. Khi không chắc chắn sẽ đọc kiểm tra lần nữa. Dùng lại handle và bộ đệm cho các đoạn sao chép. Giữ kiểm tra file nền trước và sau, xác minh toàn bộ SHA-256 file tạm, flush cuối, công bố file và xác nhận sau khi thành công.
8. Client chuyển tiếp nhận diện kho qua ACTIVE_V8614 ở thư mục theo dõi hoặc thư mục cha. Tự đo tải ổ cục bộ, giãn nhịp đọc và giảm số luồng kiểm tra khi bận. Phối hợp qua tải ổ đo được, không cần chia sẻ thông tin đăng nhập. Nếu không đọc được dấu nhận diện, Client vẫn dùng đồng bộ chuẩn.
9. Kiểm kê OFF nhường khi PROTECT. Retention giảm nhịp khi bận và vẫn được chạy. Không sửa thời hạn xóa, quy tắc xác nhận hoặc mốc nhận trong ADS. Đợt quét có thể kéo dài hơn.
10. Hiển thị trạng thái và các chỉ số ngay trên màn hình chính. Khi cần đo kỹ, Compare log ghi thống kê kiểm tra. FILESYNC_PERF_METRICS=1 trong tiến trình thử bổ sung thống kê hiệu năng.

## Giới hạn kiểm chứng

Thử nghiệm cục bộ Windows x64, NTFS và loopback. Các bài thử tải nhiều luồng không thay cho 100 PC thật. Chưa cắt điện vật lý, chưa chạy riêng trên Windows 7, chưa cài lên máy sản xuất. Kiểm tra thêm bằng dữ liệu vận hành. Ưu tiên theo dõi độ trễ, hàng chờ, số file đã xác nhận, thời gian đến Server cuối và khả năng phản hồi ứng dụng trong cùng khoảng tải. Xem Ket-qua.md và Results trong gói mã nguồn.
