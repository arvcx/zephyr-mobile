# Rotation dan Factory

## Factory: mulai dari satu baris pendek

Factory mengulangi harvest, memproses crop, menanam ulang, lalu menyimpan surplus.
Fitur ini membutuhkan baris **Dirt**, bukan sembarang platform. Pilih seed dari
inventory agar tidak perlu menebak ID.

1. Buka Automation > Factory. Isi Farm world, atau tekan **Use current world**.
   Pilih crop lewat **Seed from inventory**. Seed ID tetap tersedia untuk input
   manual; nama item mengikuti item database yang dipakai bot.
2. Berdiri di atas Dirt pada awal baris, tekan **Row starts at bot**. Bergerak
   ke ujung baris yang sama, tekan **Row ends at bot**. Floor Y adalah koordinat
   Dirt di bawah kaki; seed ditanam pada Floor Y - 1. Contoh: Left 10, Right 19,
   Floor Y 12 berarti 10 pohon pada X 10–19, Y 11. Sediakan seed atau pohon
   yang dapat dipanen untuk mengisi baris tersebut.
3. Untuk crop blok: pilih tile PnB kosong di luar baris. Tombol **PnB on tile
   right of bot** mengambil tile di sebelah kanan, bukan tile yang ditempati
   bot. Pastikan bot bisa berjalan ke samping tile itu. Untuk Wheat: masukkan
   koordinat Food Grinder yang sudah dipasang di Farm world.
4. Isi Storage world (boleh WORLD|DOORID), lalu Drop X/Y: posisi bot saat drop
   di storage. Bila sudah berdiri di lokasi storage, gunakan **Use bot position
   for storage**. Bila storage dan farm sama, lokasi drop harus jauh dari area
   pengambilan hasil factory.
5. Periksa pesan validasi, jumlah seed dan panjang baris. Hubungkan bot, hentikan
   task lain, lalu nyalakan Enable. Coba satu baris pendek lebih dahulu.

**Store at** adalah ambang jumlah seed (180–200). Bot menyimpan surplus sambil
menahan seed sejumlah panjang baris untuk penanaman ulang. Wheat yang sudah
menjadi Flour dikirim ke storage tanpa menunggu jumlah seed mencapai ambang.
Factory tidak membangun Dirt, menyiapkan storage atau memasang grinder otomatis.

## Rotation

- Farm: satu WORLD atau WORLD|DOORID per baris, sesuai urutan kunjungan.
- Seed ID: seed dari crop yang ingin diharvest/replant. Aktifkan Collect farm
  drops bila hasil ingin dikumpulkan; blacklist collection tetap dihormati.
- Abaikan Home bila hanya ingin harvest/replant: matikan **PnB in Home**.
  Bila digunakan, Home membutuhkan block ID yang cocok dengan seed tersebut.
- Storage opsional: **Seeds to keep** adalah jumlah seed yang ditahan. Bot
  menunggu konfirmasi inventory sesudah drop; drop parsial/tidak terkonfirmasi
  tidak dianggap selesai. WORLD|DOORID juga berlaku untuk Home dan Storage.
- Durasi farm minimum 30 detik; rest berlaku di antara kunjungan farm. Batas
  gems 0 menonaktifkan penghentian berdasarkan saldo.

Kedua task yang dimulai secara eksplisit tetap diproses ketika otomasi latar
belakang dipause. Collector latar belakang diserahkan kepada task agar tidak
mengambil kembali seed yang baru disimpan. Saat memasuki door, task menunggu
peta baru; peta lama tidak dianggap sebagai tanda sudah tiba.

## Verifikasi dan batas

Pengujian menggunakan fixture world/inventory dan koneksi ENet loopback, bukan
akun game live. Format tujuan, timeout door, drop parsial, konfirmasi penanaman,
pohon yang masih tumbuh, proses Wheat, konflik collector dan ticking saat
background pause memiliki tes regresi. Tidak ada jaminan keberhasilan live atau
perubahan protokol yang diasumsikan dari hasil tes lokal.

### Hasil pengujian revisi ini — 2026-12-01

- Debug x64 application: build exit 0.
- Release x64 application: build exit 0. Post-build signing tetap memberi warning;
  Get-AuthenticodeSignature mengembalikan NotSigned.
- GameTests: 401 passed, 0 failed (termasuk 6 Factory dan 8 Rotation).
- UITests: 73 passed, 0 failed.
- ProtocolTests: 39 passed, 0 failed.
- SmokeTests: 69 passed, 0 failed.
- CoreTests: 50 passed, 0 failed.
- LicenseTests: 26 passed, 0 failed (output LicenseTests-Audit).
- Total enam suite: **658 passed, 0 failed**; seluruh runner dibangun ulang
  terhadap library Debug terbaru. Whitespace diff check bersih.

Regression tambahan juga memeriksa bahwa collection dapat dinyalakan setelah
fase farm Rotation dimulai. Validasi Plant/Splice memakai helper format world
yang sama; seluruh GameTests tetap lulus setelah helper digunakan bersama.

File utama yang berubah: src/Bot/Farming/FarmingEngine.cpp/.hpp,
src/Bot/Bot.cpp, src/UI/Panels/BotDetailPanel.cpp, tests/GameTests.cpp,
tests/UITests.cpp dan dokumen ini. Binary terbaru berada di
build-vs/x64/Release/Zephyr.exe. Tidak ada login akun game live, commit, push,
atau regenerasi kandidat BLA/xollvm pada perubahan ini.
