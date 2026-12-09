### Pengaturan Dasar Dialog (Header)

set_default_color|`o
usage: set_default_color|`o
details: Mengatur warna teks default untuk seluruh dialog. Simbol `o sering digunakan untuk warna oranye. Ini harus selalu menjadi perintah pertama setelah memulai dialog.

add_quick_exit|
usage: add_quick_exit|
details: Menambahkan tombol 'X' di sudut kanan atas dialog, memungkinkan pemain untuk menutup dialog dengan cepat.

### Komponen Teks dan Label

add_label_with_icon|big/small|Text Here``|left|itemid|
usage: add_label_with_icon|big|Help & Rules``|left|18|
details: Menambahkan teks label dengan ikon item di sampingnya. Parameter 'big' atau 'small' mengontrol ukuran font. Item ID (misalnya, 18 untuk Pintu) menentukan ikon yang ditampilkan.

add_textbox|Text here``|left|
usage: add_textbox|Hi Growtopian``|left|
details: Menambahkan blok teks panjang, ideal untuk deskripsi, aturan, atau pesan sambutan. Teks diposisikan di sebelah kiri.

add_smalltext|Text here|left|
usage: add_smalltext|Platinum Gem Locks : Rp 5.000|left|
details: Menambahkan teks dengan font yang sangat kecil, sering digunakan untuk detail harga, catatan kaki, atau informasi tambahan.

add_achieve|titleButton|description|itemid|
usage: add_achieve|titleButton|description|123|
details: Menambahkan elemen yang menyerupai tampilan pencapaian (Achievement), bagus untuk daftar dengan judul, deskripsi singkat, dan ikon.

add_custom_label|0|target:barBG_2;top:1.35;left:0.01;size:small;|
usage: add_custom_label|0|target:barBG_2;top:1.35;left:0.01;size:small;|
details: Menambahkan label teks yang sangat spesifik dan dapat diposisikan secara custom menggunakan koordinat relatif (`top`, `left`) dan ukuran.

### Komponen Input dan Interaktif

add_text_input|return_ofinput||text|max char/max huruf|
usage: add_text_input|item_search_field|`oSearch By Name:||30|
details: Menambahkan kolom input teks yang memungkinkan pemain memasukkan data. Parameter termasuk ID kembalian (`return_ofinput`), label, dan batas karakter (misalnya, 30).

add_player_picker|return_ID|Select Player:|
usage: add_player_picker|select_player|Select Player:|
details: Menambahkan elemen UI yang memungkinkan pemain untuk memilih nama pemain dari daftar, biasanya digunakan untuk fitur interaksi antar pemain.

add_searchable_item_list|item_list_string|listType:iconGrid;resultLimit:55;|input_field_return_ID|
usage: add_searchable_item_list|1, 10, 2, 5, 3, 100|listType:iconGrid;resultLimit:55;|item_search_field|
details: **Fitur Pencarian Langsung.** Menambahkan daftar item yang dapat difilter secara dinamis oleh input dari kolom teks. Parameter terakhir harus sama dengan ID kembalian dari `add_text_input` di atasnya.

add_checkbox|return_ID|checkbox text|initial_state_1_or_0|
usage: add_checkbox|checkbox_status_online|`wOnline``|1|
details: Menambahkan kotak centang standar. ID kembalian akan dikirim saat dialog ditutup. Angka 1 berarti dicentang, 0 berarti tidak dicentang.

max_checks|number|
usage: max_checks|1|
details: Digunakan sebelum grup `add_checkbox` untuk membatasi jumlah kotak centang yang dapat dipilih dalam satu grup (misalnya, `max_checks|1` untuk membuat pilihan radio button).

add_checkicon|return_ID|label|noflags|itemid||0|
usage: add_checkicon|gems|GEMS|noflags|14590||0|
details: Menambahkan ikon yang dapat diklik (berbentuk ikon item) dengan label. Sering digunakan untuk memilih opsi atau mata uang.

add_button_with_icon||END_ROW|noflags|0||
usage: add_button_with_icon||END_ROW|noflags|0||
details: Khusus digunakan untuk mengakhiri baris horizontal item `add_checkicon`, memaksa item berikutnya untuk memulai baris baru.

### Komponen Tombol (Button)

add_button|dialog_returnOfButton|Text here|0|0|
usage: add_button|rules|I accept these rules!|0|0|
details: Menambahkan tombol standar. ID kembalian (`rules`) adalah nilai yang akan diterima oleh server saat tombol ini diklik.

add_small_font_button|dialog_returnOfButton|Text here|0|0|
usage: add_small_font_button|privacy_policy|Text here|0|0|
details: Tombol standar yang menggunakan font yang lebih kecil.

add_url_button|dialog_returnOfButton|Text here``|noflags|https://linkhere.com||0|0|
usage: add_url_button|faq|`wFAQ``|noflags|https://growtopiagame.com/faq||0|0|
details: Menambahkan tombol yang akan membuka tautan URL yang ditentukan saat diklik.

add_url_button||Warp To WORLD|NOFLAGS|OPENWORLD|JZUV|
usage: add_url_button||Warp To WORLD|NOFLAGS|OPENWORLD|JZUV|
details: Variasi `add_url_button` yang dikonfigurasi untuk fungsi internal seperti Warp ke World, di mana "OPENWORLD" adalah perintah dan "JZUV" adalah nama world-nya.

add_image_button|return_ID|image_path.rttex|layout_style|url|confirmation_text|
usage: add_image_button|iotm_layout|interface/large/gazette/website.rttex|3imageslayout|https://www.eternity.site|Do you want to open the EterNity Website?|
details: Menambahkan tombol besar yang berupa gambar. Dapat dihubungkan ke URL dan menampilkan pesan konfirmasi sebelum membuka tautan.

add_button_with_icon|returnOfDialog|text|staticBlueFrame|itemid||
usage: add_button_with_icon|grow_button|Grow!|staticBlueFrame|32||\nadd_button_with_icon||END_LIST|noflags|0||
details: Menambahkan tombol dengan teks, ikon item, dan bingkai berwarna (staticPurpleFrame, staticBlueFrame, staticYellowleFrame) di sekelilingnya. `END_LIST` digunakan untuk baris baru.

add_custom_button|return_ID|key:value;key:value;|
usage: add_custom_button|invitetoguild|image:interface/large/player_wrench.rttex;image_size:227,57;frame:0,16;width:0.27;min_width:60;|
details: Tombol yang sangat fleksibel dan dapat dikonfigurasi menggunakan pasangan kunci-nilai (key:value) untuk mengatur gambar, ukuran, warna, dan penempatan.

### Struktur dan Tata Letak

add_spacer|small/big|
usage: add_spacer|small|
details: Menambahkan spasi vertikal kosong, baik 'small' atau 'big', digunakan untuk memisahkan elemen dialog dan meningkatkan keterbacaan.

add_custom_break|
usage: add_custom_break|
details: Menambahkan jeda visual kustom, berfungsi mirip dengan spacer atau garis pemisah.

add_custom_margin|x:0;y:16|
usage: add_custom_margin|x:0;y:16|
details: Menambahkan margin atau padding kustom ke elemen yang akan datang, mengontrol ruang di sekitar elemen dalam sumbu X (horizontal) dan Y (vertikal).

reset_placement_x|
usage: reset_placement_x|
details: Mengatur ulang posisi horizontal (`X`) penempatan elemen dialog. Sering digunakan setelah menambahkan elemen kustom yang mungkin telah mengubah posisi default.

### Pengaturan Warna (Lanjutan)

set_border_color|R,G,B,A
usage: set_border_color|255,255,255,255
details: Mengatur warna bingkai (border) dialog menggunakan nilai RGBA (Red, Green, Blue, Alpha).

set_bg_color|R,G,B,A
usage: set_bg_color|0,0,0,128
details: Mengatur warna latar belakang (background) dialog menggunakan nilai RGBA. Nilai Alpha (A) mengontrol transparansi (128 = transparan sebagian).

### Penutup Dialog (Footer)

end_dialog|dialog_returnOfButton||text here``|
usage: end_dialog|login_page_rules_ui||I accept these rules!``|
details: **Perintah Wajib Terakhir.** Menutup dialog dan menambahkan tombol aksi utama. ID kembalian (`login_page_rules_ui`) akan dikirim kembali ke server saat tombol diklik.