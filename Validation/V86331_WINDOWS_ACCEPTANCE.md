# V8.6.33.1 — nghiệm thu Windows cần thực hiện

**Trạng thái của toàn bộ bảng dưới đây: CHƯA CHẠY tại môi trường tạo gói.** Đây là checklist cho máy Windows thử nghiệm; không phải kết quả PASS. Không tạo lỗi hết ổ hoặc kill ứng dụng trên máy đang giữ dữ liệu sản xuất.

Build `FileSync.sln`, Release | x64, bằng Visual Studio 2022/MFC. Dùng bản `FileServer.exe` và `FileClient.exe` cùng gói. Không cần ký EXE. Chuẩn bị share thường theo quy tắc V33 và một thư mục chứa `FileClient.exe` trùng WatchRoot.

| Ca | Thao tác | Kết quả cần quan sát |
| --- | --- | --- |
| Build native | Rebuild solution, mở hai EXE | Không lỗi compiler/linker/resource; caption V8.6.33.1; button/dialog hiển thị được ở độ phân giải đang dùng. |
| Client cũ chưa vá | Giữ Client V33 gốc, chọn HostKey | `INITIAL_INSTALL_REQUIRED`; không giả định TCP mất là tiến trình đã Exit; không thay EXE. |
| Đang chạy, không bận | Client đã vá đang online; Copy một HostKey | Client Stop/Exit bình thường; đợi guard giải phóng và ít nhất 5 giây; `COPIED`; không tự chạy lại. |
| EXE cùng dữ liệu | Browse đúng EXE hiện tại rồi Copy | Vẫn yêu cầu Exit nếu đang chạy, vẫn copy; không có version gate hoặc ALREADY_CURRENT bỏ qua Exit. |
| Client đã Exit sạch | Dùng Exit của Client đã vá trước, sau đó Copy | `STOPPED_READY`, copy được mà không cần phiên TCP đang hoạt động. |
| Client chạy nhưng mất TCP | Ngắt kết nối FileSync, giữ UNC hoạt động | Không nhận được Exit; Server báo chưa kết nối/không xác nhận, không thay EXE. |
| Quét snapshot/hash lâu | Copy khi Client đang quét/tính hash nhiều dữ liệu | UI Server đáp ứng; lệnh không làm hỏng ACK của phiên transfer. Nếu hết chờ trước khi Client chấp nhận và file intent đã được dọn, lệnh đến muộn bị bỏ qua. |
| Đang gửi literal/chunk | Copy khi đang truyền một file lớn | Lệnh Exit được nhận trong vòng chờ ACK; Stop hoàn tất trước receipt; sau mở Client thủ công, hàng đợi hoạt động tiếp. |
| WAL dừng lỗi | Tạo lỗi WAL có kiểm soát trên volume thử nghiệm | Không có receipt dừng sạch; remote copy Exit giữ Client hiện diện và báo hủy; EXE không bị thay. |
| Stop vượt 10 giây | Trì hoãn worker/Stop trên máy thử | Remote Exit không bị watchdog 10 giây cưỡng bức tắt; Server chỉ thay khi proof hợp lệ, hoặc báo chưa xác nhận. |
| Kill Client | Kill Client trước khi có receipt rồi Copy | Guard Running bị bỏ lại không được nhận là CleanStopped. Mở lại Client đã vá và Exit sạch trước lần copy tiếp. |
| Startup trong lúc copy | Mở Client khi Server đang giữ guard độc quyền | Client thông báo copy đang diễn ra rồi đóng; không chạy đồng bộ bằng EXE đang được thay. |
| Sai WatchRoot | Chọn thư mục dữ liệu khác thư mục EXE | Không Exit/thay EXE bằng mapping đoán; hiển thị lỗi/không xác nhận. |
| Hai HostKey cùng IP | Hai thư mục Client riêng trên một PC; chỉ chọn một | Chỉ đúng root/boot/job được chấp nhận; không thoát hoặc thay file của thư mục còn lại. |
| Share/quyền lỗi | Sai tên share, mất quyền ghi hoặc xóa | Lỗi UNC rõ; giai đoạn chuẩn bị thất bại trước Exit; EXE cũ không bị truncate. |
| Server thiếu chỗ cache/backup | Volume thử không đủ chỗ | Browse hoặc backup thất bại; Client chưa bị yêu cầu Exit. |
| Client thiếu chỗ staging | Volume đích thử không đủ chỗ | Stage copy thất bại trước Exit; EXE cũ còn nguyên. |
| Nguồn không phải EXE | Chọn file rỗng, PE hỏng, DLL đổi đuôi, x86 hoặc >128 MiB | Browse từ chối; không yêu cầu chứng thư. |
| Nguồn chính là đích UNC | Browse `FileClient.exe` đang cài thông qua UNC rồi Copy | Bản chụp đã tách khỏi file nguồn; handle nguồn đã đóng; Exit/copy cùng dữ liệu hoàn tất. |
| Nguồn đổi sau Browse | Browse rồi build lại/xóa file nguồn | Copy dùng bản chụp đã chọn; Browse lại mới lấy dữ liệu mới. |
| Dọn cache | Browse lại, đóng dialog, thoát/kill Server thử | Handle cache đóng; file cache được Windows xóa theo DELETE_ON_CLOSE. Kill Server không đồng nghĩa dọn được intent/stage từ xa. |
| Mất mạng trước thay file | Ngắt SMB khi backup/stage/đợi Exit | Không báo COPIED; backup/stage/chi tiết lỗi phù hợp; không fallback ghi đè trực tiếp. |
| Mất mạng khi/thay xong | Lỗi có kiểm soát trong ReplaceFile/readback | `COPY_UNCERTAIN` nếu không xác định được; giữ backup và stage còn tồn tại, kiểm tra thực trạng trước khi khôi phục. |
| File đang bị giữ | Một chương trình mở EXE không chia sẻ ghi/xóa | Kiểm tra cuối hoặc ReplaceFile báo lỗi; không báo thành công giả. |
| Server bị kill | Kill lúc request chưa được nhận hoặc lúc Copy | Ghi nhận khả năng intent/stage còn lại; không hứa tự hủy lệnh chậm sau crash. Kiểm tra lại đích và backup trước lần tiếp. |
| Chọn nhiều/hủy batch | Chọn 3 HostKey; Stop after current khi máy đầu đang xử lý | Hoàn tất máy hiện tại rồi dừng; máy chưa đến lượt không nhận Exit. |
| Lỗi giữa batch | Chọn nhiều, tạo lỗi tại máy thứ hai | Dừng batch tại lỗi; các máy sau chưa bị yêu cầu Exit. |
| Đóng Server khi đang copy | Exit Server trong lúc dialog worker hoạt động | Đợi HostKey hiện tại/worker xong rồi mới tiếp tục Exit Server; không dùng watchdog để cắt ngang copy. |
| Mở Client lại thủ công | Sau COPIED, mở EXE tại PC | Cấu hình/HostKey giữ nguyên; WAL cũ được xử lý bởi logic V33; Health/reconnect vẫn báo trên Server. |
| Hồi quy đồng bộ | Tệp mới/thay đổi, file lớn, nhiều WatchRoot, mất/kết nối lại | Hành vi đồng bộ và dữ liệu đầu ra giống V33 gốc. |

Ghi lại version binary, Windows version, share/NTFS, thời điểm, status/detail và log Client/Server cho từng ca thực tế. Vòng polling Exit 120 giây không giới hạn được thời gian của mọi lời gọi SMB đồng bộ; khi đường mạng treo, Stop after current vẫn phải đợi thao tác hiện tại kết thúc.
