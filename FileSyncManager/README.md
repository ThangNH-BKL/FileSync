# FileSync x64 · Control tích hợp Manager

## Máy mới

Chọn **một** trong các bản dưới đây. Chỉ cần đưa tệp tương ứng vào thư mục dữ liệu trước lần mở đầu tiên.

| Tệp | Dùng cho |
|---|---|
| `FolderService\FileClient.exe` | Service chạy ngay trong thư mục dữ liệu. Chọn bản này nếu trước đây bạn dùng FolderService trên D, E, G hoặc H. |
| `Standard\FileClient.exe` | Worker chạy tập trung trong Program Files, theo dõi thư mục đã đăng ký. |
| `Standard\FileClient_Zline.exe` | Bản Standard dùng cấu hình Zline theo tên EXE khi đăng ký. Giữ nguyên tên. |

1. Mở EXE tại thư mục nguồn, chọn đăng ký Windows Service, kiểm tra IP, port và token nếu hộp thoại yêu cầu. Xác nhận cài Control và các yêu cầu quyền quản trị của Windows sau khi kiểm tra tệp. Chọn Desktop thì chỉ đồng bộ khi ứng dụng mở.
2. Lần đầu, ứng dụng tạo `%ProgramFiles%\FileSyncClient\FileClientControl.exe`. Trên máy thông thường đường dẫn là `C:\Program Files\FileSyncClient\FileClientControl.exe`. Khi đăng ký các nguồn tiếp theo, ứng dụng sử dụng lại Control đã được bảo vệ. Không chạy lệnh cài Manager riêng, không nhập thủ công phạm vi tìm.
3. Trong Services, kiểm tra `FileSyncManager` và từng `FileSyncClient_<ID>`. Manager sử dụng cùng EXE với Control nhưng chạy ở tiến trình riêng. Tắt cửa sổ Control không dừng Manager hoặc các Client. Manager sử dụng LocalSystem, worker sử dụng LocalService. Khi vừa cài xong, kiểm tra tình trạng dịch vụ và kết quả đồng bộ tại Server.
4. Nếu hệ thống báo Client đã đăng ký nhưng chưa bật theo dõi NTFS, hãy xử lý nguyên nhân trước khi di chuyển thư mục. Sau đó dừng nguồn, chọn dòng của nguồn và bấm **Enable Manager...**. Bấm **Start selected** cho nguồn cần chạy.

Không phân phối FileSyncManager.exe riêng trong bản này. `Server\FileServer.exe` là bản Server hỗ trợ NOTE như gói trước. Nếu đang dùng đúng bản này, giữ Server hiện có. Cấu hình Zline có sẵn trong mã nhị phân nên chỉ phân phối gói trong nội bộ.

## Nâng cấp máy có service hiện hữu

Áp dụng cho các service độc lập `FileSyncClient_<ID 64 ký tự>`. Dịch vụ thế hệ cũ chỉ tên `FileSyncClient` dùng chung nhiều nguồn chưa hỗ trợ chuyển tự động sang mô hình này.

1. Làm thử trên một PC. Ghi lại trạng thái của các nguồn, đường dẫn EXE, Watch folder và tiến độ. Sao lưu EXE, cấu hình và dữ liệu cần bảo toàn ngoài phạm vi theo dõi. Giữ nguyên dịch vụ, Registry, `%ProgramData%\FileSyncClient\Workers`, WAL, thư mục đích và `.fsync_state`. Thực hiện trước khi di chuyển thư mục. Với nguồn đã chuyển từ trước và chưa lưu ID NTFS, cần đưa đúng thư mục về vị trí cũ khi đăng ký theo dõi lần đầu.
2. Stop an toàn các nguồn cần nâng cấp và chờ dừng hẳn. Nếu có Manager cũ, dừng dịch vụ `FileSyncManager` sau khi nó hoàn tất mọi thao tác đổi đường dẫn. Đóng giao diện Control. Không gỡ dịch vụ. Khi nhiều worker chạy cùng một EXE trong Program Files, phải dừng các worker dùng chung tệp đó trước khi ghi đè.
3. Cập nhật theo đúng mô hình đã cài.

| Thành phần hiện có | Cách nâng cấp |
|---|---|
| EXE của dịch vụ nằm trong thư mục dữ liệu | Dùng `FolderService\FileClient.exe` ghi đè đúng EXE ở vị trí đã đăng ký. |
| EXE dịch vụ nằm trong `%ProgramFiles%\FileSyncClient` | Dùng `Standard\FileClient.exe` ghi đè worker trong Program Files và cập nhật EXE mở từ thư mục nguồn theo đúng tên cũ, kể cả Zline. |
| Đã có `FileClientControl.exe` cũ | Dùng tệp `UpgradeOnly\FileClientControl.exe` tương ứng bản Standard để thay trong `%ProgramFiles%\FileSyncClient` khi Control và Manager đã dừng. Đây là bản sao của Standard được đặt sẵn tên cho máy cũ. |
| Chưa có Control | Mở FileClient.exe mới tại thư mục dữ liệu để cài Control. |

4. Mở Control trong Program Files. Đánh dấu các nguồn vừa cập nhật, bấm **Enable Manager...**, kiểm tra danh sách đường dẫn và xác nhận với quyền quản trị. Nếu ứng dụng đã đề nghị bật theo dõi khi mở một nguồn đã dừng và thao tác thành công, có thể bỏ qua nguồn đó. Kết quả cần báo số nguồn bật thành công bằng số nguồn chọn. Nếu đã cài Manager rời, giữ tệp cũ tại chỗ cho đến khi hoàn tất chuyển dịch vụ Manager sang Control. Nếu Manager cũ còn chạy, hãy dừng nó rồi chọn lại Enable Manager.
5. Bật lại đúng những nguồn đã chạy trước đó. Nguồn đã Stop được giữ dừng. Trạng thái đã bật theo dõi không đồng nghĩa Server đã nhận xong dữ liệu. Kiểm tra DONE, số lượng file và đối chiếu mẫu với đích cũ.

Những lần cập nhật tiếp theo, đóng Control và dừng Manager trước khi thay Control. Sau khi thay EXE worker, bấm **Enable Manager...** khi nguồn đang dừng để duyệt lại mã băm EXE. Việc thay Control luôn cần dùng bản đã được quản trị viên kiểm tra. Ứng dụng không âm thầm ghi đè Control cũ từ thư mục dữ liệu.

## Khi thư mục thay đổi

- Manager tự lấy ổ từ Watch folder đã đăng ký. Ví dụ, Control chạy trên C nhưng dữ liệu ở E thì tra cứu thư mục trên E. Dùng định danh của thư mục NTFS, không duyệt toàn bộ tệp trên ổ. Phạm vi đồng bộ vẫn là thư mục gốc và các bộ lọc đã cấu hình.
- Sau khi dịch vụ Manager chạy, lượt kiểm tra đầu tiên bắt đầu sau khoảng 10 giây. Những lượt sau cách nhau khoảng 60 giây cộng với thời gian xử lý. Khi mất đường dẫn hoặc dấu nguồn, Manager kiểm tra ổ, ID thư mục, thời gian tạo, dấu ẩn `.FileSyncIdentity`, quyền truy cập, đường dẫn chồng lấn và SHA-256 của EXE. Không xóa hoặc chỉnh sửa dấu này.
- Nếu Windows khóa EXE đang chạy, Stop nguồn trước khi di chuyển. Di chuyển nguyên thư mục trên cùng ổ NTFS cố định, giữ nguyên tên EXE và quyền đọc của dịch vụ. Chờ đường dẫn cập nhật trong Control, sau đó Start nếu trước đó đã Stop. Không tạo service mới cho đường dẫn vừa di chuyển. Nếu không đủ bằng chứng để tự chạy lại, nguồn giữ dừng để kiểm tra.
- Thư mục đích trên Server tiếp tục dùng tên logic đã đăng ký trước đó khi IP và cấu hình Server không đổi. Sau khi di chuyển, kiểm tra nguồn thật trong Control, trạng thái DONE và nội dung file tại đích cũ. Tạo thử một file hợp lệ trước và một file sau khi di chuyển. Khởi động lại PC, kiểm tra đúng service, đường dẫn và dữ liệu trước khi nhân rộng.
- Chỉ hỗ trợ tự động với cùng volume NTFS cố định và ký tự ổ còn hợp lệ. Copy rồi xóa bản gốc, đổi ổ, thay ổ khác cùng ký tự, mất dấu, EXE thay đổi, quyền không đủ, đường dẫn quá dài, junction hoặc chồng nguồn cần xử lý riêng. Nếu bị chặn, bảo toàn cả dữ liệu và hàng đợi, kiểm tra NOTE và log. Không nới quyền toàn ổ. Nếu di chuyển sai, dừng nguồn và đưa chính thư mục gốc về đường dẫn đã xác minh.
- WAL lưu sự kiện thay đổi. File đã bị xóa trước khi Client kịp đọc đủ dữ liệu không thể được phục dựng từ WAL. Duy trì bản sao lưu khi nâng cấp hoặc di chuyển.

## Phạm vi đã kiểm tra

Đọc `Kiem-thu.md` trước khi triển khai. Windows Service Control Manager được mô phỏng trong các bài thử cài đặt. Chưa thay đổi các service đang sử dụng trên PC và chưa thử cài đặt thật, UAC hay khởi động lại Windows.
