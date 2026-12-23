# FileSync Manager trên Windows x64

Manager là một dịch vụ Windows riêng do quản trị viên cài một lần nếu cần theo dõi đường dẫn. Lệnh `--install` dùng đúng tệp EXE đang chạy, đăng ký `FileSyncManager` tự khởi động bằng LocalSystem và không thay thế Manager đã cài. Mỗi dịch vụ `FileSyncClient_<ID>` giữ tài khoản LocalService và chỉ được quản lý sau khi chạy `--enroll` cho ID tương ứng.

## Nâng cấp tại chỗ

1. Ghi lại các nguồn đang chạy. Dừng các nguồn cần cập nhật bằng FileClientControl, chờ dừng hẳn, sao lưu EXE và dữ liệu cần giữ. Thay bằng bản FileClient có hỗ trợ Manager, đúng loại FolderService hoặc Program Files đã cài. Giữ nguyên dịch vụ, thư mục nguồn ban đầu, cấu hình, token, nhật ký và hàng đợi.
2. Đặt `FileSyncManager.exe` ở thư mục cố định được bảo vệ nằm ngoài tất cả nguồn, ví dụ `C:\Program Files\FileSyncManager`. Chạy PowerShell với quyền quản trị viên ngay tại thư mục này.
3. Chạy các lệnh dưới đây. Thay `ID_64_KY_TU` bằng đúng ID trong kết quả `--list`. Chỉ định một thư mục cha vừa đủ để tìm khi đổi tên hoặc chuyển thư mục. Ví dụ này dùng nguồn `D:\Models\A`.

```powershell
.\FileSyncManager.exe --install
.\FileSyncManager.exe --list
.\FileSyncManager.exe --enroll ID_64_KY_TU 'D:\Models'
.\FileSyncManager.exe --check
```

4. Lặp `--enroll` cho từng nguồn cần quản lý. Bật lại những nguồn trước đó đang chạy trên FileClientControl. Nếu đăng ký lúc worker đang chạy, hãy dừng rồi bật lại một lần để nạp cấu hình mới. Xác nhận nguồn gửi được tệp thử và Client Folder trên Server hiển thị đúng trước khi đổi thư mục.
5. Sau mỗi lần thay bản FileClient hợp lệ, dùng lại `--enroll` để duyệt mã SHA-256 mới tại đường dẫn hiện đang đăng ký. Nếu nhiều nguồn dùng chung một EXE ở Program Files, duyệt lại cho từng nguồn dùng EXE đó.

## Khi thư mục đổi vị trí

Manager kiểm tra sau khoảng 10 giây kể từ khi khởi động, rồi sau 60 giây kể từ khi mỗi lượt kiểm tra kết thúc. `--check` kiểm tra tại chỗ, không ghi cấu hình. Manager chỉ tìm trong phạm vi đã chọn trên ổ NTFS cố định. Có thể chọn chính nguồn làm phạm vi, ví dụ `D:\A`. Nếu sau khi di chuyển, `D:\A` trở thành thư mục cha chứa nguồn gốc tại `D:\A\B`, Manager có thể tìm lại nguồn bên trong. Nếu cả `D:\A` đổi tên sang `D:\B` thì cần xác nhận phạm vi mới. Không chọn gốc ổ đĩa.

- Khi thỏa điều kiện tự động, Manager kiểm tra ID dịch vụ, dấu `.FileSyncIdentity`, số sê-ri ổ, ID thư mục NTFS, thời gian tạo, mã SHA-256 của EXE, quyền truy cập và đường dẫn chồng với nguồn khác. Sau đó Manager dừng an toàn riêng worker cần chuyển và cập nhật đăng ký hiện có. `StableWatchRoot` và đường dẫn hàng đợi WAL được giữ nguyên.
- Một nguồn bị dừng chủ động qua FileClientControl, có dấu `disabled` hoặc đã bị Windows vô hiệu hóa sẽ không tự bật. Manager có thể bật lại nguồn đang chạy trước lúc sửa hoặc đã được quan sát đang chạy và Windows báo không tìm thấy đường dẫn hay tệp khi khởi động. Với nguồn đã dừng, dùng `--rebind` để sửa đường dẫn rồi bật lại thủ công.
- Nếu worker đang được khởi động lại, Manager đợi tối đa 45 giây để nhận `manager.ready` với PID và ID tương ứng. Xác nhận này cho biết worker đã mở được nguồn. Hãy kiểm tra đồng bộ thực tế trên Server. Nếu sửa lỗi thất bại, Manager cố khôi phục cấu hình cũ, giữ worker dừng và ghi NOTE. Nếu đường dẫn cũ có EXE lạ, Manager giữ nhật ký chuyển đổi và chặn khôi phục cho đến khi quản trị viên xử lý.
- Với nguồn chuyển ổ hoặc đổi ID thư mục NTFS, cần tự xác minh dữ liệu đã chuyển đầy đủ, bao gồm tệp ẩn `.FileSyncIdentity` và quyền đọc của dịch vụ. Xác nhận thủ công bằng lệnh dưới đây. Kiểm tra nguồn cũ đã chuyển đi, không còn bản đang dùng trùng ID. Tránh xóa bản gốc khi chưa kiểm chứng bản sao.

```powershell
.\FileSyncManager.exe --rebind ID_64_KY_TU 'E:\Models\A' 'E:\Models'
.\FileSyncManager.exe --check
```

Cả hai chế độ đều chặn đường dẫn mạng, junction, bí danh ngắn, thư mục chồng lẫn và tệp EXE có thể bị tài khoản thường thay thế. Chủ sở hữu các đường dẫn được kiểm tra phải thuộc Administrators, SYSTEM hoặc TrustedInstaller. Không cấp quyền ghi rộng trên ổ đĩa. Việc tìm kiếm dừng ở thư mục đã có dấu nhận dạng và bị giới hạn 4.096 thư mục cùng 100.000 mục mỗi lần. Nếu quét không đầy đủ hoặc tìm thấy ID trùng, Manager không tự chọn nguồn. Chọn phạm vi nhỏ và tránh để bản sao lưu trong đó.

## Dừng quản lý

Lệnh `sc.exe stop FileSyncManager` dừng theo dõi, dịch vụ worker vẫn hoạt động độc lập. Dùng `sc.exe start FileSyncManager` để tiếp tục. Nên chờ hoàn tất mọi lần chuyển đường dẫn trước khi dừng. `--forget` tắt quản lý nguồn, giữ dấu nhận dạng, đường dẫn logic và WAL. `--uninstall` từ đúng tệp Manager đã cài chỉ gỡ dịch vụ Manager. Để bỏ đăng ký theo dõi vĩnh viễn, chạy `--forget` với từng ID trước khi gỡ.

```powershell
.\FileSyncManager.exe --forget ID_64_KY_TU
.\FileSyncManager.exe --uninstall
```

## Build và kiểm thử

Từ Developer Command Prompt x64 của Visual Studio 2022, tại thư mục chứa `FileSyncManager`, chạy

```cmd
msbuild FileSyncManager\FileSyncManager.vcxproj /p:Configuration=Release /p:Platform=x64
FileSyncManager\RunLab.cmd
```

Tệp đầu ra nằm trong `build\x64\Release`. Bộ kiểm thử dùng thư mục tạm riêng để đổi tên, chuyển thư mục con, tạo bản trùng ID, kiểm tra fingerprint NTFS và thay đổi nội dung tệp mẫu. Trạng thái dừng, ACL và các lỗi giao dịch được mô phỏng. Kiểm thử không cài dịch vụ hoặc thay đổi Registry. Cần chạy thử trên máy Windows riêng với quyền thật trước khi triển khai toàn bộ.
