# LyricDesk

Overlay lirik karaoke mengambang untuk **Spotify desktop** di Windows 10/11.

Lirik lagu yang sedang diputar tampil di atas semua jendela, dengan isian per kata seperti karaoke.
LyricDesk berupa satu program C++ kecil: file `.exe` sekitar **465 KB**, memory sekitar **3–6 MB**,
dan tidak perlu diinstal.

## Fitur

- **Lirik sinkron** dari [LRCLIB](https://lrclib.net), dengan isian karaoke per kata
  (timing per kata asli kalau tersedia, kalau tidak diperkirakan dari panjang kata)
- **Romanisasi**: Korea (dikerjakan offline di PC), Jepang, China, dan aksara lain.
  Bisa ditampilkan di bawah lirik asli atau menggantikannya.
- **Terjemahan** ke 22 bahasa, tampil di bawah tiap baris
- **Bisa diatur**: 6 preset, font, ukuran, ketebalan, perataan, warna, transparansi latar,
  outline, bayangan, sudut, baris berikutnya, judul lagu
- **Click-through**: overlay bisa dikunci supaya klik tembus ke jendela di belakangnya
  (misalnya saat main game atau kerja)
- **Kontrol Spotify** dari tray: play/pause, next, previous
- **Sync offset** kalau lirik terasa terlalu cepat atau lambat
- **Start with Windows** (opsional)
- Bisa untuk Spotify **Free**, tanpa login dan tanpa API key

## Download

1. Ambil `LyricDesk.exe` dari halaman [**Releases**](../../releases).
2. Jalankan. Ikon LyricDesk muncul di system tray.
3. Buka **Spotify desktop** dan putar lagu.

> Windows SmartScreen mungkin memberi peringatan karena file-nya tidak ditandatangani.
> Klik **More info → Run anyway**, atau build sendiri dari source (lihat di bawah).

## Cara pakai

| Aksi | Cara |
| --- | --- |
| Tampilkan / sembunyikan overlay | `Ctrl + Alt + O`, atau klik kiri ikon tray |
| Kunci / buka kunci (click-through) | `Ctrl + Alt + L`, atau tombol gembok di overlay |
| Geser overlay | drag di mana saja pada overlay (saat tidak terkunci) |
| Ubah ukuran | drag tepi atau sudut overlay |
| Buka menu pengaturan | klik kanan ikon tray, klik kanan overlay, atau tombol ☰ di overlay |
| Kembalikan posisi overlay | menu → *Move overlay to the default place* |
| Keluar | menu → *Quit* |

Tombol ☰, gembok, dan ✕ muncul di pojok kanan atas overlay saat kursor berada di atasnya
(hanya saat overlay tidak terkunci).

## Pengaturan

Semua pengaturan ada di menu tray:

- **Look**: preset, font (dialog font Windows), ukuran dan ketebalan teks, perataan, warna highlight,
  warna teks, transparansi teks yang belum dinyanyikan, warna dan transparansi latar, sudut,
  outline, bayangan, baris berikutnya, judul lagu, animasi 60 fps
- **Romanization**: off / di bawah lirik / ganti lirik
- **Translation**: off atau pilih bahasa tujuan
- **Sync offset**: ±0,1 dan ±0,5 detik, atau reset

Pengaturan disimpan di `%APPDATA%\LyricDesk\native.ini`. File ini bisa dibuka dari menu
→ *Open settings file*, diedit langsung, dan perubahannya dipakai otomatis dalam 2 detik.

<details>
<summary>Isi <code>native.ini</code></summary>

```ini
[overlay]
font=Segoe UI Variable Display
fontSize=34           ; 14–96 (px)
fontWeight=800        ; 300–900
sungColor=#ffffff     ; warna kata yang sudah dinyanyikan
unsungColor=#ffffff   ; warna kata yang belum
unsungOpacity=45      ; 0–100 (%)
bgColor=#0c0c12
bgOpacity=72          ; 0–100 (%)
radius=16             ; 0–40 (px)
outline=0             ; 0–6 (px)
outlineColor=#000000
shadow=50             ; 0–100 (%)
align=center          ; left | center | right
showNext=1
showTitle=0
fps=30                ; 30 | 60

[window]
visible=1
locked=0
x=...                 ; posisi dan ukuran dalam piksel layar
y=...
width=...
height=...

[lyrics]
offsetMs=0            ; -5000–5000; positif = lirik muncul lebih awal
romanization=below    ; off | below | replace
translate=0
translateTo=id        ; id, en, ms, jw, su, ja, ko, zh-CN, zh-TW, th, vi, tl, hi, ar, es, pt, fr, de, it, nl, ru, tr
```

</details>

## Privasi

- **Spotify** dibaca lewat *Windows Media Controls* di PC ini (judul, artis, album, posisi lagu).
  Tidak ada login dan tidak ada data akun yang dipakai.
- **Lirik** diambil dari [LRCLIB](https://lrclib.net) berdasarkan judul, artis, album, dan durasi lagu.
- **Romanisasi Jepang/China dan terjemahan** memakai layanan web gratis Google Translate (tidak resmi),
  jadi lirik lagu yang sedang diputar dikirim ke Google. Romanisasi Korea dikerjakan offline.
  Matikan romanisasi dan terjemahan di menu kalau tidak ingin mengirim lirik ke Google.
- Bacaan kanji dan terjemahan mesin kadang kurang tepat.

## Batasan

- Hanya membaca **aplikasi Spotify desktop** di PC ini. Lagu yang diputar di HP atau di Spotify Web Player
  tidak terbaca.
- Overlay tampil di atas game yang berjalan *borderless / windowed*, bukan *exclusive fullscreen*.
- Tidak semua lagu punya lirik sinkron di LRCLIB.

## Build dari source

Butuh **Visual Studio Build Tools 2022 atau 2026** dengan workload
**Desktop development with C++** (berisi compiler MSVC dan Windows SDK).

```bat
build.cmd
```

Hasilnya `build\LyricDesk.exe`, satu file yang bisa dipindah ke mana saja.

Tes cepat untuk bagian lirik (LRCLIB, parser LRC, romanisasi, terjemahan; butuh internet):

```bat
test\b.cmd
```

## Kenapa ringan

- **Satu proses tanpa browser atau runtime**: Win32 + Direct2D + DirectWrite. Direct2D dipakai dalam
  mode software, jadi driver GPU tidak dimuat ke dalam proses.
- **Menggambar seperlunya**: latar, bayangan, outline, dan baris lain digambar sekali setiap baris lirik
  berganti. Tiap frame hanya isian karaoke yang digambar ulang, dan hanya kalau ada yang berubah.
  Saat lagu di-pause tidak ada frame sama sekali.
- **Data seperlunya**: lirik, romanisasi, dan terjemahan hanya disimpan untuk lagu yang sedang diputar.
- **Memory dikembalikan**: tiap 15 detik memory yang tidak terpakai dikembalikan ke Windows.

## Struktur

```
src/main.cpp      jendela overlay, rendering, tray, menu, shortcut
src/media.cpp     membaca Spotify lewat Windows media session (C++/WinRT)
src/lyrics.cpp    LRCLIB, parser LRC + timing per kata, romanisasi, terjemahan
src/settings.cpp  native.ini (+ impor sekali dari versi Electron lama, kalau ada)
src/util.cpp      UTF-8/UTF-16, JSON, HTTPS (WinHTTP)
src/app.manifest  DPI-aware per monitor, UTF-8
test/test.cpp     tes cepat bagian lirik
build.cmd         skrip build
```

## Lisensi

[MIT](LICENSE). Lirik disediakan oleh [LRCLIB](https://lrclib.net). LyricDesk tidak berafiliasi dengan Spotify.
