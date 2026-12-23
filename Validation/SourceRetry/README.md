# Kiểm thử nguồn đã đăng ký và đường dẫn metadata dài

Chạy trên ổ NTFS cục bộ, trong **x64 Native Tools Command Prompt for VS 2022**,
từ thư mục gốc mã nguồn. Build trước cấu hình Release x64 để có
`build\x64\Release\Common.lib`. Cần Python 3.9 trở lên.

Kiểm tra nhanh việc tạo chỉ mục dài hơn 260 ký tự, khởi động lại cả Client và
Server, so sánh từng byte và xác nhận không truyền lại tệp còn nguyên.

```bat
python -u Validation\SourceRetry\run.py --long-path-only
```

Chạy riêng bài kiểm thử đầy đủ để kiểm tra thay thế thư mục khi đang đồng bộ,
chặn thư mục có ID sai, thử lại sau khoảng 60 giây, nhận cả tệp sinh trong
khoảng gián đoạn và khôi phục khi khởi động Client trước khi nguồn sẵn sàng.
Bài này mất khoảng hai phút.

```bat
python -u Validation\SourceRetry\run.py
```

Mỗi lần chạy dùng thư mục ngẫu nhiên mới bên dưới thư mục tạm, ghi đường dẫn
vào dòng đầu và giữ lại nhật ký để đối chiếu. Nếu thư mục tạm quá dài, thêm
`--lab D:\Lab` với thư mục cục bộ ngắn, có sẵn và cho phép ghi.
Chương trình biên dịch một bản ServerEngine riêng chỉ lắng nghe tại 127.0.0.1.
Client dùng cổng tạm, token ngẫu nhiên, thư mục nguồn, đích và WAL mới.
Phép thử dùng trực tiếp ClientEngine và ServerEngine, không đăng ký
Windows Service hay kết nối với Client đang vận hành.

Phép thử chỉ xác nhận đường dẫn chỉ mục trong kho và dữ liệu thử nghiệm.
Các giới hạn độ dài của những thành phần khác cần được kiểm tra riêng.
