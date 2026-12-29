# FileSync · Bản sửa đồng bộ và bảo toàn dữ liệu

Mã gốc là [ThangNH-BKL/FileSync tại 40d284c](https://github.com/ThangNH-BKL/FileSync/tree/40d284c1b8f623a2fa4d3878d88a7f1d30900981). Bản này sửa mã nguồn Client, Server và Manager. Cần kiểm thử trên Windows x64 và NTFS trước khi đưa vào vận hành.

## Kết quả cần đạt

Với mỗi đường dẫn được phép đồng bộ, Server cần giữ đúng tên, chữ hoa thường, các thư mục cha, loại đối tượng và nội dung hiện hành. Mốc so sánh là thư mục Client đã được ánh xạ trên Server. Ví dụ, nếu Client theo dõi `D:\DuLieu` và Server nhận từ `192.168.1.10`, hãy so sánh với `<ServerRoot>\192.168.1.10\D\DuLieu` theo ánh xạ đã đăng ký. Phần đường dẫn bên dưới phải trùng nhau. Các thư mục bao ngoài như IP và ổ đĩa là phần quản lý của Server.

Cả tệp, thư mục rỗng và thư mục gốc đã ánh xạ đều cần giữ **thời gian tạo và sửa cuối**. Hai đầu truyền giá trị FILETIME UTC gốc với đơn vị 100 ns. Thời điểm truy cập cuối không nằm trong phạm vi đồng bộ. Đồng hồ nhận của Server dùng cho chính sách lưu giữ được tách riêng trong luồng NTFS của tệp.

## Những thay đổi chính

| Vấn đề | Cách xử lý trong bản sửa | Mã nguồn chính |
|---|---|---|
| Lỗi ký tự phân cách khiến Client không biên dịch được | Sửa ký tự gạch chéo ngược và kiểm tra đường dẫn trước khi tạo lô dữ liệu | ClientEngine.cpp |
| Server thiếu thư mục rỗng, áp lại giờ cũ hoặc bỏ qua khi đặt giờ thất bại | Tạo cả cây hợp lệ, lưu đúng cách viết tên, đặt giờ từ con đến gốc. Sau khi ghi tệp, lưu trữ hoặc nhận thay đổi trực tiếp, đưa các thư mục cha vào hàng chờ kiểm tra lại. Lỗi đặt giờ được thử lại và chặn trạng thái Done | DirectorySync.h, ClientSession.cpp, ServerFileTimes.h |
| Tên tiếng Việt hợp lệ bị tính quá dài | Đếm theo đơn vị UTF-16 của từng thành phần. Tách giới hạn này khỏi giới hạn giao thức UTF-8. Bật khai báo hỗ trợ đường dẫn dài cho hai ứng dụng | PathSanitizer.cpp, các tệp manifest |
| Đổi A thành B rồi tạo lại A trong 500 ms làm mất sự kiện B | Gộp theo tên đích trong watcher và hàng đợi RAM. Giữ riêng yêu cầu xóa theo phiên bản | Watcher.cpp, SyncQueue.cpp |
| Bản hiện hành nằm ở tên có hậu tố khi Client tạo lại tệp lúc mất mạng | Trong chế độ quản lý phiên bản có hỗ trợ thời gian gốc, đợi bản tạm qua kiểm tra SHA-256 và thời gian. Lưu bản cũ bằng nhật ký chuyển tên có thể phục hồi, dành lại tên chính rồi công bố tệp mới. Tên bị chiếm giữa chừng sẽ chặn ghi đè | FileVersionStore.h, ClientSession.cpp |
| Relay dừng sau khi nguồn trung gian được cập nhật giờ tạo | Khi giờ tạo thay đổi, kiểm tra mã ổ đĩa và chỉ số thư mục kèm handle đã giữ trong phiên hoặc dấu nhận diện của nguồn đã đăng ký. Từ chối thư mục khác dù có cùng đường dẫn | SourceRootGuard.h, Watcher.cpp, FileSyncManager |
| Nhập hàng đợi bị gián đoạn hoặc tệp chờ giữ hết lượt gửi | Giữ lại dữ liệu nhập dở, nhập lại từ WAL gốc, bảo vệ dữ liệu mồ côi. Hoãn đúng số thứ tự khi tệp bị khóa và giới hạn thời gian chờ quét bù | SegmentedEventLog.h, ClientEngine.cpp |
| Kế hoạch delta vượt số đoạn cho phép | Phát tuần tự các đoạn dữ liệu tối đa 64 KiB. Vẫn kiểm tra hàm băm của dữ liệu gốc, bản tạm và nguồn trước khi xác nhận | ByteRangeDelta.h, ClientEngine.cpp, ClientSession.cpp |
| Rủi ro ghi đè và ghi chưa bền vững | Trả lỗi khi flush thất bại, từ chối bản gốc không đọc được, kiểm tra lại bản gốc sau khi băm bản tạm, giữ kiểm tra đường dẫn và reparse point | FileIo.cpp, ClientSession.cpp, PathSanitizer.cpp |

## Kết quả kiểm thử

| Nhóm | Kết quả và phạm vi |
|---|---|
| Linux, GCC 14, C++17 | 44/44 chương trình trong Tests/Portable và 2/2 trong Tests/v5 chạy thành công. Ba bài dùng mô phỏng Windows từng không biên dịch được đã được cập nhật |
| Cây thư mục | Kiểm tra logic 180 cấp, thư mục rỗng, thứ tự con trước cha, thay đổi đồng thời, cha đến sau con, thử lại sau lỗi. Đây là kiểm tra logic trong bộ nhớ |
| Hàng đợi | Thử riêng 1.000.000 sự kiện, mở lại và phát lại, 219.898.670 byte nhật ký và 3.907 lần flush trong lần chạy. Có thử thiếu dung lượng, khởi động lại, lỗi CRC và ACK cũ |
| Mất kết nối | Mô phỏng tại 20%, 50%, 80% và 99%. Đối chiếu nội dung sau khi tiếp tục truyền |
| Tên và dữ liệu lớn | Mô phỏng A → B rồi tạo lại A. Tên gồm 84 chữ ế và đuôi .csv dài 256 byte UTF-8 được chấp nhận. Kiểm tra logic chia đoạn ở 131.072.000.001 byte và ngưỡng bảng chữ ký, chưa truyền tệp vật lý cỡ này |
| Bảo toàn phiên bản | Thử riêng bằng mô phỏng các hàm lưu bản cũ với ba điểm ngắt ghi, trùng tên, tệp khóa và yêu cầu phát lại. Có thêm bài kiểm tra native trong Tests/test_file_versioning.cpp |
| Windows x64 | Đã biên dịch chéo và liên kết chương trình Tests và FileSyncManager bằng MinGW-w64. Chưa build giao diện MFC bằng MSVC và chưa chạy tiến trình Windows trên NTFS. Môi trường Linux chặn socket của Wine |
| Công cụ đối chiếu | Trên Linux đã thử 8 tình huống với tùy chọn chỉ kiểm tra giờ sửa, gồm sai nội dung cùng kích thước, thư mục rỗng sai giờ, thiếu đường dẫn, có phần dư và liên kết |

## Chạy lại trước khi triển khai

1. Dùng bản sao riêng để thử. Sao lưu cả dữ liệu Server, thư mục trạng thái `.fsync_state`, cấu hình, định danh nguồn và hàng đợi phía Client. Giữ các luồng NTFS khi sao lưu. Tránh để người dùng hoặc ứng dụng khác cùng ghi vào cây đích.
2. Dùng Visual Studio 2022 có C++ x64, MFC và Windows SDK. Mở Developer Command Prompt ở thư mục chứa FileSync.sln. Chạy `Validation\Run-Integrity.cmd`. Kịch bản build Release x64, build Manager và chạy Tests.exe. Dùng ổ NTFS cục bộ cho thư mục tạm. Nếu cài theo dạng FolderService, build thêm bằng `Build-FolderService.cmd`.
3. Chỉ triển khai thử sau khi bộ kiểm thử Windows thành công. Cập nhật đồng bộ phiên bản Server, Client và Manager nếu có dùng. Chọn một nguồn thử, kiểm tra sau khi hết hàng chờ, sau khi khởi động lại và sau một lần ngắt mạng. Xem nhật ký nếu có lỗi DIR_TIMES hoặc TIMESTAMP.
4. Trên máy Windows có quyền đọc hai thư mục, dùng Python 3.10 trở lên để kiểm tra khi nguồn đã ngừng thay đổi. Thay hai đường dẫn mẫu bằng đường dẫn thực tế. Chọn đúng thư mục gốc đã ánh xạ.

```bat
py -3 Validation\compare_sync_tree.py "D:\DuLieu" "\\Server\Share\192.168.1.10\D\DuLieu"
```

Công cụ chỉ đọc, so sánh đường dẫn tương đối, tên chính xác, loại đối tượng, giờ tạo, giờ sửa, kích thước và SHA-256. Mã thoát 0 là khớp, 1 là phát hiện khác biệt, 2 là không thể kiểm tra đầy đủ. Mặc định công cụ báo cả phần dư. Dùng `--allow-extra` khi đã kiểm tra các bản lưu lịch sử. Tùy chọn này chấp nhận mọi đường dẫn chỉ có trên Server, nên cần xem danh sách EXTRA. Công cụ không tự bỏ qua các thư mục được bộ lọc loại trừ.

Để chạy lại bộ kiểm thử logic trong Linux hoặc WSL có g++ và đủ dung lượng trống, dùng `bash Validation/run_integrity.sh --million`.

## Giới hạn và nguyên tắc vận hành

- Giải pháp đồng bộ một chiều ưu tiên bảo toàn dữ liệu. Không xóa hàng loạt đường dẫn cũ chỉ vì một lần quét không thấy nguồn. Các bản lưu như `A (Client_DL(1)).csv` và thư mục cũ có thể còn ở Server. Nếu tiến trình dừng giữa lúc lưu bản trước và công bố bản mới, tên chính có thể tạm vắng đến lần đồng bộ lại. Hai thao tác này không tạo thành một giao dịch NTFS duy nhất.
- Vẫn áp dụng bộ lọc cấu hình và quy tắc loại trừ sẵn có như Log, Logs, tên thư mục chứa _ME hoặc .collector, tệp chẩn đoán và liên kết chuyển hướng. Chế độ chỉ giữ bản mới nhất của relay, chính sách tự dọn và không đồng bộ lại tệp đã xóa vẫn có hiệu lực nếu được bật. Kiểm tra kỹ các tùy chọn này với nguồn cần lưu trữ lâu dài.
- Giới hạn giao thức hiện tại là 1.024 byte UTF-8 cho đường dẫn tương đối và 255 đơn vị UTF-16 cho mỗi thành phần. Đường dẫn dài còn phụ thuộc vào Windows và hệ thống tệp. Nếu vượt giới hạn, xem nhật ký và xử lý trước khi nghiệm thu.
- Chỉ nên dùng kết quả Done cùng với phép đối chiếu trên cây dữ liệu đứng yên. Nhiều tệp đang mở hoặc liên tục thay đổi có thể khiến lượt kiểm tra chưa kết thúc. Không có ảnh chụp nhất quán cho toàn bộ dữ liệu ứng dụng đang ghi.
- Bản ZIP chỉ chứa nguồn và tài liệu. Khi áp dụng patch vào mã gốc, dùng `git apply --check FileSync_40d284c.patch` rồi `git apply FileSync_40d284c.patch`. Hãy build sạch để tránh chạy nhầm tệp thực thi có sẵn trong kho gốc.
