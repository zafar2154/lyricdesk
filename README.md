# LyricDesk

Overlay lirik karaoke mengambang untuk **Spotify desktop** di Windows 10/11.

Lirik lagu yang sedang diputar tampil di atas semua jendela, dengan isian per kata seperti karaoke.
Ada juga jendela utama berisi cover album, kontrol lagu, lirik yang ikut bergulir, dan pengaturan.
LyricDesk berupa satu program C++ kecil: file `.exe` sekitar **670 KB**, tidak perlu diinstal.
Memory sekitar **3–6 MB** saat hanya overlay yang berjalan, dan sekitar **20–27 MB** selama jendela
utama dibuka. Begitu jendela utama ditutup, memory-nya dikembalikan.

## Fitur

- **Lirik sinkron** dari [LRCLIB](https://lrclib.net), dengan isian karaoke per kata
  (timing per kata asli kalau tersedia, kalau tidak diperkirakan dari jumlah suku kata dan tempo lagunya)
- **Romanisasi**: Korea (dikerjakan offline di PC), Jepang, China, dan aksara lain.
  Bisa ditampilkan di bawah lirik asli atau menggantikannya.
- **Terjemahan** ke 22 bahasa, tampil di bawah tiap baris
- **Animasi mengikuti lirik**: di overlay, baris berikutnya membesar dan naik ke tempat baris aktif seperti
  daftar yang menggulir, sementara baris lama naik dan memudar. Di overlay dan jendela utama, hanya kata yang
  sedang dinyanyikan yang melompat sekali dengan halus lalu kembali ke tempatnya, dan nada panjang diberi pendar.
  Animasi pergantian baris mengikuti setelan *Animation effects* Windows.
- **Bisa diatur**: 6 preset, font, ukuran, ketebalan, perataan, warna, transparansi latar,
  outline, bayangan, sudut, baris berikutnya, judul lagu
- **Click-through**: overlay bisa dikunci supaya klik tembus ke jendela di belakangnya
  (misalnya saat main game atau kerja)
- **Jendela utama**: cover album, judul, progress bar (klik untuk lompat), play/pause, next, previous,
  dan lirik sinkron yang bergulir otomatis (klik satu baris untuk lompat ke sana, scroll untuk melihat
  baris lain). Latarnya memakai warna dari cover album, seperti versi Electron.
- **Pengaturan lengkap** di jendela utama (ikon ⚙): tab Lyrics, Overlay (dengan preview), Language,
  dan General
- **Kontrol Spotify** dari jendela utama atau tray: play/pause, next, previous
- **Sync offset** kalau lirik terasa terlalu cepat atau lambat
- **Start with Windows** (opsional)
- Bisa untuk Spotify **Free**, tanpa login dan tanpa API key

## Download

1. Ambil `LyricDesk.exe` dari halaman [**Releases**](../../releases).
2. Jalankan. Jendela utama dan ikon LyricDesk di system tray muncul.
   Kalau LyricDesk start bersama Windows, yang muncul hanya overlay dan ikon tray.
3. Buka **Spotify desktop** dan putar lagu.

> Windows SmartScreen mungkin memberi peringatan karena file-nya tidak ditandatangani.
> Klik **More info → Run anyway**, atau build sendiri dari source (lihat di bawah).

## Cara pakai

| Aksi | Cara |
| --- | --- |
| Buka jendela utama | klik kiri ikon tray, menu → *Show LyricDesk*, atau jalankan `LyricDesk.exe` lagi |
| Tampilkan / sembunyikan overlay | `Ctrl + Alt + O` (menampilkan overlay menutup jendela utama) |
| Pindah ke overlay saja | tombol *Overlay* di jendela utama: overlay tampil tanpa kunci, jendela utama tertutup |
| Kunci overlay (click-through) | tombol gembok di overlay, atau `Ctrl + Alt + L` |
| Buka kunci | arahkan kursor ke posisi gembok di overlay lalu klik gemboknya, `Ctrl + Alt + L`, menu tray, atau tombol *Overlay* di jendela utama |
| Geser overlay | drag di mana saja pada overlay (saat tidak terkunci) |
| Ubah ukuran | drag tepi atau sudut overlay |
| Kembali ke jendela utama | tombol mikrofon (karaoke) di overlay |
| Buka menu pengaturan | klik kanan ikon tray atau klik kanan overlay |
| Kembalikan posisi overlay | menu → *Move overlay to the default place* |
| Play/pause, next, previous di jendela utama | `Space`, `Ctrl + →`, `Ctrl + ←` |
| Keluar sepenuhnya | tombol ✕ di overlay atau di jendela utama, atau menu → *Quit*. Tidak ada yang tersisa berjalan di background. |
| Pindah dari jendela utama ke overlay | tombol *Overlay* di jendela utama (jendela utama tertutup, overlay muncul) |

Jendela utama dan overlay bergantian: selama jendela utama terbuka, overlay disembunyikan;
saat overlay ditampilkan, jendela utama ditutup.

Tombol mikrofon (karaoke), gembok, dan ✕ (Quit) muncul di pojok kanan atas overlay saat kursor berada di atasnya.
Saat overlay terkunci, hanya gembok yang muncul, dan hanya ketika kursor tepat di posisinya; klik untuk membuka kunci.

## Pengaturan

Pengaturan paling mudah diubah di jendela utama → ikon ⚙ (sama seperti versi Electron):

- **Lyrics**: tema latar (warna album, gelap, hitam, custom), warna highlight, font, ukuran, ketebalan,
  perataan lirik di jendela utama
- **Overlay**: preview, tampil/sembunyi, preset, warna dan transparansi latar, sudut, font, ukuran,
  ketebalan, warna teks, outline, bayangan, perataan, baris berikutnya, judul lagu
- **Language**: romanisasi dan terjemahan, masing-masing bisa dinyalakan untuk jendela utama
  dan/atau overlay
- **General**: 30/60 fps, start with Windows, kembalikan posisi overlay, buka file pengaturan

Hampir semuanya juga ada di menu tray:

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
romanizeMain=1        ; romanisasi di jendela utama
romanizeOverlay=1     ; romanisasi di overlay
translate=0
translateTo=id        ; id, en, ms, jw, su, ja, ko, zh-CN, zh-TW, th, vi, tl, hi, ar, es, pt, fr, de, it, nl, ru, tr
translateMain=1
translateOverlay=1

[main]
theme=album           ; album | dark | black | custom
bgColor=#1d1b2e       ; latar untuk tema custom
sungColor=#ffffff     ; warna highlight lirik
font=Segoe UI Variable Display
fontSize=100          ; 60–160 (%)
fontWeight=800        ; 300–900
align=left            ; left | center
x=...                 ; posisi dan ukuran jendela utama dalam piksel
y=...
width=...
height=...
maximized=0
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
  Animasi pergantian baris hanya memakai buffer tambahan selama ~0,4 detik.
  Saat lagu di-pause tidak ada frame sama sekali.
- **Data seperlunya**: lirik, romanisasi, dan terjemahan hanya disimpan untuk lagu yang sedang diputar.
- **Jendela utama hanya ada saat dibuka**: cover album baru dibaca saat jendela dibuka. Latar
  (cover yang di-blur + gumpalan warna) digambar di seperempat resolusi lalu diperbesar. Panel kiri
  disimpan sebagai gambar jadi, sehingga tiap frame hanya lirik dan progress bar yang digambar ulang.
  Saat jendela ditutup, semua bitmap, teks, dan buffer-nya dibuang.
- **Memory dikembalikan**: tiap 5 detik memory yang tidak terpakai dikembalikan ke Windows.

## Struktur

```
src/main.cpp      jendela overlay, rendering, tray, menu, shortcut
src/ui.cpp        jendela utama: player, lirik bergulir, pengaturan
src/app.h         state yang dipakai bersama main.cpp dan ui.cpp
src/media.cpp     membaca Spotify lewat Windows media session (C++/WinRT), termasuk cover album
src/lyrics.cpp    LRCLIB, parser LRC + timing per kata, romanisasi, terjemahan
src/settings.cpp  native.ini (+ impor sekali dari versi Electron lama, kalau ada)
src/util.cpp      UTF-8/UTF-16, JSON, HTTPS (WinHTTP)
src/app.manifest  DPI-aware per monitor, UTF-8
src/app.rc        ikon aplikasi + info versi
src/app.ico       ikon (dibuat oleh tools/make_icon.py, desainnya sama dengan versi Electron)
test/test.cpp     tes cepat bagian lirik
build.cmd         skrip build
```

## Lisensi

[MIT](LICENSE). Lirik disediakan oleh [LRCLIB](https://lrclib.net). LyricDesk tidak berafiliasi dengan Spotify.
