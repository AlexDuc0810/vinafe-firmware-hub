# VINA FE — Kho Lưu Trữ Firmware & Mã Hàng

Kho lưu trữ tập trung các file nạp (`.hex`, `.bin`), cấu hình Fuse bit, loại MCU và sơ đồ nạp theo từng **Mã Hàng**, tự động xuất bản thành trang web tra cứu trên **Cloudflare**.

## Cấu trúc thư mục

```text
VinaFE_Firmware_Hub/
├── index.html                        # Trang web tra cứu & tải file nạp theo Mã Hàng
├── firmware/
│   ├── HP250418-01569-GBF/           # Mỗi Mã Hàng là 1 thư mục riêng
│   │   ├── info.json                 # Thông tin MCU, Fuse bit, chân nạp, mô tả file
│   │   ├── 01_BonTieuNam_ATtiny13.hex
│   │   ├── 02_XaNuocKhongDelay_ATtiny13.hex
│   │   └── main.c                    # (Tùy chọn) Lưu kèm mã nguồn để khỏi mất code
│   └── _TEMPLATE/                    # Thư mục mẫu (tự động bỏ qua khi build)
│       └── info.json
├── tools/
│   └── attiny13-gbf.html             # Trình tùy chỉnh thời gian riêng cho mã GBF
├── scripts/
│   └── build-catalog.mjs             # Tự quét firmware/ -> sinh dist/catalog.json & kiểm tra checksum .hex
└── package.json
```

## Cách kết nối GitHub → Cloudflare (1 lần duy nhất)

1. Tạo một **Repository** trên GitHub (nên chọn **Private** để bảo mật code công ty), ví dụ: `vinafe-firmware-hub`.
2. Đẩy (hoặc kéo thả) toàn bộ thư mục này lên nhánh `main` của GitHub.
3. Vào **Cloudflare Dashboard** → **Workers & Pages** → **+ Create application** → **Connect GitHub** (hoặc **Continue to Pages** → **Connect to Git**).
4. Chọn repo `vinafe-firmware-hub` và cấu hình Build:
   - **Build command:** `npm run build`
   - **Output / Assets directory:** `dist`
   - *(Nếu dùng Workers Builds thay vì Pages: Deploy command đặt là `npx wrangler deploy --assets=./dist --name=vinafe-firmware-hub`)*
5. Bấm **Save and Deploy** → hoàn tất!

## Cách thêm Mã Hàng mới về sau (chỉ mất 30 giây, không cần cài Git)

1. Mở trang web Kho Firmware → bấm nút **`＋ Tạo info.json Mã Hàng Mới`** → điền thông tin → tải file `info.json`.
2. Tạo thư mục đặt tên theo **Mã Hàng** trên máy (VD: `HP260501-01888-RF`), cho `info.json` + các file `.hex` / `.bin` vào trong.
3. Vào GitHub → mở thư mục `firmware/` → **Add file → Upload files** → kéo thả nguyên thư mục đó vào → **Commit changes**.
4. Cloudflare tự động build `catalog.json`, kiểm tra checksum `.hex` và cập nhật trang web sau ~15 giây!
