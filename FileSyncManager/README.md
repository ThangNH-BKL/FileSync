# FileSync x64 · Giữ ngày giờ gốc qua Server trung gian

## Nâng cấp trên một PC thử trước

1. Ghi lại nguồn đang chạy, đường dẫn dịch vụ và phiên bản EXE. Sao lưu dữ liệu, cả luồng NTFS bổ sung nếu có, cùng cấu hình trước khi thay phần mềm. Thử trên bản sao kho hoặc thư mục riêng.
2. Khi nâng cấp máy chủ có kho cũ, tạm tắt Retention trong giai đoạn đối chiếu nếu muốn tránh quét xóa trước khi sửa thời gian. Dừng Server an toàn, thay bằng Server\FileServer.exe, rồi khởi động lại. Làm trên Server cuối trước, sau đó Server trung gian. Giữ nguyên kho và .fsync_state.
3. Trên máy trung gian, cập nhật cả FileClient gửi tiếp. Nên tạm dừng nguồn chuyển tiếp cho tới khi nguồn gốc đã đối chiếu xong với Server trung gian. Cập nhật Client ở máy phát sinh dữ liệu. Không cần gỡ hoặc đăng ký lại các service độc lập đang sử dụng. Giữ Registry, ID, .FileSyncIdentity, WAL và thư mục Workers.
4. Dừng các nguồn dùng chung EXE trước khi thay tệp. Chọn Standard\FileClient.exe nếu worker chạy trong Program Files, FolderService\FileClient.exe nếu worker chạy trực tiếp tại thư mục dữ liệu. Giữ tên launcher Zline nếu dùng Standard\FileClient_Zline.exe. Khi nâng Control, đóng giao diện và dừng dịch vụ FileSyncManager, thay %ProgramFiles%\FileSyncClient\FileClientControl.exe bằng bản UpgradeOnly. Dùng Check Manager và Enable Manager để xác nhận lại bản EXE đã đổi cho các nguồn đang dùng tính năng này. Chỉ mở lại các nguồn đã chạy trước khi bảo trì.
5. Chờ dữ liệu nguồn đồng bộ tới Server trung gian rồi mở lại Client chuyển tiếp. Giữ thiết lập chỉ giữ bản mới nhất theo IP chuyển tiếp nếu đang dùng. Đối chiếu hai đầu, kiểm tra hàng đợi và log DONE, sau đó bật lại chính sách Retention đã chọn. Việc bật lại có thể quét xóa ngay các tệp thực sự quá hạn. Tệp đã có thời điểm nhận từ trước không được gia hạn khi bật lại.

## Bốn thay đổi

- Client lấy Date created và Date modified từ tệp nguồn bằng FILETIME UTC, độ phân giải 100 ns. Server áp dụng sau khi xác minh SHA-256 trên tệp tạm và kiểm tra lại khi đưa ra tên chính thức. Client chuyển tiếp đọc hai giá trị vừa được giữ nguyên. Không chỉnh thời gian trong nội dung TXT, CSV hoặc LOG.
- Khi trùng nội dung nhưng sai ngày giờ, cả Fast unchanged và chế độ thường đều kiểm tra lại và có thể sửa thuộc tính. Quét lại không tạo thời điểm nhận mới cho tệp có bản ghi hợp lệ. Dữ liệu phải còn tại nguồn, nằm trong bộ lọc và không bị chính sách chặn đồng bộ lại.
- Dòng DONE của mỗi Server có thêm received_utc cho thời điểm hoàn tất ghi thành công theo đồng hồ của Server đó. Tiền tố log vẫn dùng giờ địa phương. Tệp không đổi không tạo dòng DONE mới chỉ để gia hạn.
- Retention dùng thời điểm Server chuẩn bị công bố phiên bản đã kiểm tra. Mỗi Server tự tạo bản ghi cục bộ trong luồng NTFS FileSync.Received.v1 gắn với chính tệp đó. Đếm đủ 7 ngày từ mốc nhận cục bộ, sau đó xử lý trong lần quét hợp lệ tiếp theo. Tệp mới được ghi nhận cả khi Retention đang tắt. Không thay đổi chính sách lịch sử xóa, điều kiện No resync deleted hay cơ chế bảo vệ tệp đang sử dụng.

## Điều kiện cần lưu ý

- Dùng kho đích NTFS hỗ trợ alternate data streams (ADS) và quyền ghi thuộc tính trên cả hai Server. Không cần bật tùy chọn mới. Nếu không lưu được bản ghi hoặc không đặt được thời gian, phần mềm không gửi xác nhận thành công cho lần truyền đó. Xem TIMESTAMP_STAGE, TIMESTAMP_REPAIR và log lỗi ghi. Có thêm chi phí ghi metadata và đọc luồng thời gian khi quét Retention.
- Bản ghi hỏng hoặc không đọc được sẽ ngăn xóa. Tệp cũ chưa có luồng, kể cả tệp bị mất luồng khi sao chép hoặc khôi phục bằng công cụ không hỗ trợ ADS, vẫn theo chính sách cũ lấy mốc muộn hơn giữa ngày tạo và ngày sửa. Hãy sao lưu và khôi phục đủ ADS để tránh xóa sớm. Khi lần đầu sửa thuộc tính sai của tệp cũ chưa có bản ghi, Server lấy thời điểm sửa này làm mốc bảo vệ mới vì không thể suy ra chính xác lúc nhận ban đầu.
- Có thể nâng cấp theo từng máy. Khi một đầu còn dùng Manager8 thì hai đầu truyền nội dung theo giao thức cũ, chưa bảo đảm thời gian gốc qua chặng đó. Không quay lại bản Server cũ với Retention đang bật trên kho đã áp dụng thời gian gốc vì bản cũ không đọc mốc nhận riêng.
- Đồng hồ Server cần đúng. Windows Explorer có thể hiển thị giờ khác nhau do múi giờ. So sánh CreationTimeUtc và LastWriteTimeUtc. Nếu bản nguồn gốc đã mất và chỉ còn bản có ngày giờ bị thay đổi, không thể phục hồi chính xác mốc ban đầu từ nội dung hoặc SHA-256.

## Đối chiếu trên Windows PowerShell

Chạy cho từng bản gốc, trung gian và cuối, thay đường dẫn bằng tệp cụ thể.

```powershell
$f = Get-Item -LiteralPath 'D:\Data\report.txt'
$f.FullName
$f.CreationTimeUtc.Ticks
$f.LastWriteTimeUtc.Ticks
$f.Length
```

So sánh hai số Ticks tương ứng và nội dung tệp. Trên Windows có hỗ trợ Get-FileHash có thể dùng thêm lệnh sau.

```powershell
Get-FileHash -Algorithm SHA256 -LiteralPath $f.FullName
```

