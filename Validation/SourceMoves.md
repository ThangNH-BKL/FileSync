# FileSync x64 – Processed và lịch sử chuyển thư mục

## Nâng cấp

1. Ghi lại các nguồn đang chạy, loại service và đường dẫn chương trình. Sao lưu tệp thực thi và cấu hình. Thử trên một máy trước.
2. Stop Server và thoát hẳn qua khay hệ thống. Thay Server\FileServer.exe và mở lại với tài khoản, kho và cổng đã dùng. Với hai tầng, cập nhật Server cuối trước rồi Server trung gian.
3. Dừng an toàn các worker cùng dùng một EXE trước khi thay. Nếu service chạy trong Program Files, chọn Standard\FileClient.exe. Nếu service chạy trực tiếp trong thư mục dữ liệu, dùng FolderService\FileClient.exe tại đúng thư mục đó. Giữ tên FileClient_Zline.exe cho launcher Zline. Cập nhật cả worker chuyển tiếp nếu cần theo dõi di chuyển trên máy trung gian.
4. Nếu đang dùng Manager, xác nhận lại EXE sau thay đổi bằng Check Manager và Enable Manager cho nguồn tương ứng trong FileClientControl. Giữ nguồn đã dừng ở trạng thái dừng. Không cần gỡ và đăng ký lại service. Gói UpgradeOnly chứa bản sao Standard dành cho máy cần nâng cấp Control tích hợp. Khi thay Control, đóng giao diện và dừng FileSyncManager trước, sau đó khởi động lại Manager.
5. Giữ nguyên kho, .fsync_state, Registry, Workers, .FileSyncIdentity và WAL. Chạy lại đúng các nguồn đã chạy trước đó. Đợi quét xong, kiểm tra NOTE, trạng thái và số đếm. Để quay lại, dừng an toàn và khôi phục bộ EXE cũ phù hợp.

## Cách tính

- Mỗi nguồn online đóng góp số đã xác minh và tổng công việc của phiên hiện tại. Nguồn OFF chỉ đóng góp số đã xác minh thành công vào cả tử và mẫu. File chưa gửi từ nguồn OFF không làm tăng mẫu số. Chỉ tính một lần cho mỗi khóa nguồn, không tính các dòng chẩn đoán tạm.
- Ví dụ, online 850/1.000 và OFF 450/500 cho Processed bằng 1.300/1.450. TOTAL / COPIED của dòng OFF vẫn ghi 500 / 450. Khi kết nối lại, số liệu mới thay cho phần OFF. Dấu + chỉ số tạm thời trong quá trình kiểm kê.
- Đây là số lượt tệp đã xác minh, gồm cả Unchanged. Một file sửa nhiều lần trong phiên có thể được xác minh nhiều lần. Số này không đo dung lượng hoặc số đường dẫn duy nhất còn tồn tại sau Retention. Không quét lại ổ đĩa Server mỗi lần cập nhật màn hình.
- Khi Client đang chạy được Manager nhận diện lại sau di chuyển, worker kết nối lại và quét đầy đủ thư mục mới theo bộ lọc. Giữ mốc dữ liệu gốc trên Server, lịch sử phiên bản, quy tắc No resync deleted và Retention. Các sự kiện trong lúc quét vẫn đi qua hàng đợi. Thư mục hoặc file không đọc được cần kiểm tra quyền. Không thể khôi phục dữ liệu chưa truyền nếu nguồn đã mất.

## Lịch sử

- Phải cập nhật cả hai đầu và bật theo dõi Manager bằng NTFS File ID cho nguồn cần theo dõi. Đường dẫn hiện tại được gửi ở lần kết nối xác thực sau khi tìm lại đúng nguồn. Client cũ vẫn đồng bộ nhưng chưa gửi thông tin mới. Client bị dừng thủ công không tự bật. Không gộp hai nguồn độc lập chỉ vì trùng IP hoặc tên thư mục.
- CLIENT FOLDER và Export hiện đường dẫn mới. Cây dữ liệu giữ đường dẫn lưu trữ ban đầu. Nhấp đúp NOTE “Đường dẫn đã bị thay đổi” để xem các lần chuyển mới nhất trước. Dùng Older và Newer để xem toàn bộ và Diagnostics để xem lỗi khác.
- Nhật ký riêng dưới .fsync_state\layout_v8614\<IP>\<khóa>.binding.paths.log gồm thời điểm UTC Server ghi nhận, đường dẫn cũ và mới, ngăn bằng tab. Các kết nối lại cùng đường dẫn không tạo dòng mới. Chỉ ghi nhận các vị trí đã được báo đến Server. Không suy ra từng lần di chuyển trung gian khi máy mất kết nối hoặc lịch sử trước nâng cấp.
- Bỏ log SOURCE_DELETE_OBSERVED. Vẫn xử lý xóa, xác nhận với Client, lưu bản Client_DL khi có áp dụng và ghi cảnh báo lỗi cần thiết. Không xóa nhật ký cũ.

## Kiểm thử

Release x64, Visual Studio 2022, MFC. Dùng dữ liệu thử cách ly, kết nối loopback và hộp thoại MFC ẩn. Không thay dịch vụ hay kho đang vận hành. Chưa thử trên Windows 7, máy dây chuyền thực, mất điện đột ngột hoặc thao tác đổi thư mục bằng Windows Service đang cài tại máy người dùng.

- 135 bài hồi quy, 90.986 phép kiểm tra. 30 ca khởi động lại và ngắt giữa phiên. Hai chiều nâng cấp xen kẽ phiên bản ClientHost và bản mới với nguồn thường.
- 11 nhóm MoveLab. Gồm đổi thư mục hai lần với NTFS File ID, tên Unicode, xác nhận inventory mới của HostKey sau lần chuyển đầu là TOTAL/COPIED 7/7, khôi phục 5 mục WAL, khôi phục tệp đích từng được ACK bị mất, đọc lại nhật ký sau restart và kiểm tra nội dung không sinh bản trùng.
- 7 nhóm TimeLab gồm ngày tạo, ngày sửa, Fast unchanged, hai Server và Retention. 6 lượt 12 nguồn đồng thời, mỗi lượt kiểm tra 3.000 tệp.
- HostUi kiểm tra cách tính OFF, thay đổi đường dẫn, giữ lựa chọn, nhấp đúp NOTE và duyệt 1.700 dòng qua nhiều trang. Đọc lại 3 cặp Excel và CSV.

Để chạy lại, build FileSync.sln ở Release x64 và Build-FolderService.cmd. Dùng x64 Native Tools Command Prompt. Chạy các script trong Source\Validation theo thứ tự MoveLab.cmd, RunParallel.cmd, MultiSource.cmd, TimeLab.cmd và HostUi.cmd. Dùng Python 3 có openpyxl để chạy CheckHostReport.py. Trong RestartLab chạy Build.cmd normal relay limits baseline. TimeInterop.py cần hai bản Engine.exe chỉ lắng nghe loopback tương ứng phiên bản cũ và mới. Xem các kết quả trong Results.
