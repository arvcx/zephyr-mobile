\# PRD — Zephyr Global Banwave Monitor



\*\*Version:\*\* 1.0  

\*\*Status:\*\* Ready for implementation  

\*\*Scope:\*\* Zephyr Client, Backend API, Discord Bot, Database, VPS Deployment



\## 1. Objective



Implementasikan sistem Global Banwave Monitor yang menggunakan seluruh bot online dari pengguna Zephyr sebagai sumber telemetry.



Sistem harus mampu mengumpulkan statistik Growtopia secara global, mendeteksi dugaan banwave, membedakan banwave dengan server outage, mengirim Discord webhook logs, serta mengelola disconnect dan reconnect sesuai konfigurasi pengguna.



Implementasi harus benar-benar terintegrasi, diuji, dibuild, dan dideploy. Jangan berhenti pada tahap planning atau prototype.



\## 2. Project Location



Backend license server, API, dan Discord bot berada di:



`C:\\Users\\Oka\\Desktop\\Project\\luminous-license-server\\go-server`



Gunakan existing Zephyr client workspace dan backend tersebut.



Audit kedua codebase sebelum implementasi.



\- Reuse existing backend API.

\- Reuse existing license authentication.

\- Reuse existing Discord bot.

\- Reuse existing database.

\- Reuse existing bot lifecycle manager.

\- Reuse existing VPS deployment configuration.



Jangan membuat backend atau service terpisah apabila tidak diperlukan.



\## 3. System Architecture



```text

Zephyr User A (4 bots) ────┐

Zephyr User B (20 bots) ───┤

Zephyr User C (100 bots) ──┤

&#x20;                         |

&#x20;                 Zephyr Backend API

&#x20;                         |

&#x20;                 Telemetry Aggregator

&#x20;                         |

&#x20;                 Monitoring Engine

&#x20;                         |

&#x20;             ┌───────────┴───────────┐

&#x20;             |                       |

&#x20;      Discord Webhook         Zephyr Clients

&#x20;                                     |

&#x20;                             Connection Manager

```



Backend menjadi central source of truth.



Setiap client menerima statistik global yang sama, tetapi setiap pengguna memiliki konfigurasi threshold masing-masing.



\## 4. Client Telemetry



Setiap bot online berkontribusi mengirimkan informasi yang tersedia dari existing packet handler dan console log.



Data yang dikumpulkan:



\- Growtopia global player count.

\- Player suspension announcements.

\- World nuke announcements.

\- Individual bot suspension status.

\- Bot connection status.

\- Timestamp.

\- Anonymous client ID.

\- Anonymous bot ID.

\- Heartbeat.



Gunakan satu telemetry collector per instance Zephyr.



Jangan membuat koneksi API atau thread tambahan untuk setiap bot.



Implementasikan:



\- Asynchronous reporting.

\- Event-based reporting.

\- Batching.

\- Local deduplication.

\- Bounded event queue.

\- Heartbeat expiration.

\- Automatic cleanup.

\- User consent for telemetry.



Dilarang mengirim password, login token, proxy credentials, device fingerprint, atau seluruh raw packet.



Jangan mengarang packet ID, struktur packet, ataupun format log Growtopia. Verifikasi semuanya melalui existing source code.



\## 5. Backend API



Tambahkan modul monitoring ke existing Go backend.



Backend bertanggung jawab atas:



\- Authenticated telemetry ingestion.

\- Global player count aggregation.

\- Suspension event aggregation.

\- World nuke event aggregation.

\- Active Zephyr client count.

\- Active Zephyr bot count.

\- Monitoring status.

\- Data freshness.

\- Incident history.

\- Global statistics distribution.

\- Discord webhook delivery.



Gunakan existing authentication dan license validation.



Gunakan existing real-time communication mechanism apabila tersedia. Jika tidak tersedia, pilih mekanisme yang sesuai dengan arsitektur backend saat ini.



Backend harus tetap stabil ketika jumlah pengguna meningkat.



\## 6. Data Aggregation



Implementasikan local dan server-side deduplication.



Jika 1.000 bot menerima announcement suspension yang sama, backend hanya boleh menghitung satu event.



World nuke menggunakan prinsip yang sama.



Untuk global player count:



\- Jangan menjumlahkan player count dari seluruh bot.

\- Gunakan median dari observasi terbaru yang valid.

\- Filter invalid values dan outliers.

\- Abaikan stale observations.

\- Jangan memperlakukan banyak bot dari satu client sebagai sumber yang sepenuhnya independen.

\- Validasi telemetry sebelum memasukkannya ke global statistics.



Pisahkan jumlah pemain Growtopia dengan jumlah bot Zephyr.



\## 7. Monitoring Calculation



Hitung penurunan player count menggunakan rumus:



```text

player\_drop\_percent =

&#x20;   ((previous\_online - current\_online)

&#x20;   / previous\_online) \* 100

```



Contoh:



```text

Previous: 90123

Current:  90000

Drop:     123 players

Percent:  0.14%

```



Gunakan observation window dan baseline yang konsisten.



Pisahkan metrics berikut:



\- Player count drop percentage.

\- Observed suspension rate.

\- Unique suspensions.

\- Unique world nukes.



Penurunan player count bukan bukti pasti banwave. Gunakan suspension announcements sebagai informasi pendukung apabila tersedia.



Jangan mencampurkan world nuke dengan jumlah pemain yang terkena suspend.



\## 8. Intelligent Server Outage Handling



Sistem wajib membedakan:



\- Normal player fluctuations.

\- Elevated suspension activity.

\- Suspected banwave.

\- Mass disconnect.

\- Server instability.

\- Server outage.

\- Server maintenance.

\- Backend outage.

\- Insufficient telemetry.



Contoh kondisi:



```text

Previous players: 90123

Current players:  0

```



Expected result:



```text

Server unavailable.

Player count invalid.

Monitoring percentage unavailable.

```



Jangan menghasilkan:



```text

Banwave detected +100.00%

```



Ketika server mengalami gangguan:



\- Jangan menggunakan zero player count sebagai baseline.

\- Simpan last known valid player count.

\- Tandai statistik sebagai unavailable.

\- Jangan menganggap missing telemetry sebagai 0.00%.

\- Jangan menghasilkan false banwave alerts.

\- Jangan menganggap tidak adanya laporan sebagai bukti pemulihan.

\- Gunakan data valid dari beberapa sumber untuk mengurangi false positives.



Ketika server kembali tersedia, establish fresh baseline sebelum menghitung perubahan player count.



Maintenance hanya boleh diklasifikasikan apabila terdapat informasi pendukung yang dapat dipercaya.



\## 9. Monitoring States



Gunakan state yang jelas:



```text

NORMAL

ELEVATED\_ACTIVITY

SUSPECTED\_BANWAVE

RECOVERING

SERVER\_UNSTABLE

SERVER\_UNAVAILABLE

MAINTENANCE

INSUFFICIENT\_DATA

MONITORING\_UNAVAILABLE

```



Monitoring status, telemetry freshness, dan confidence harus dipisahkan.



Jangan melakukan perubahan state terus-menerus karena fluktuasi kecil.



\## 10. Zephyr Settings



Seluruh konfigurasi banwave harus berada pada existing \*\*Settings tab\*\* Zephyr.



Tambahkan section bernama \*\*Banwave Monitor\*\*.



Jangan membuat tab baru atau dashboard besar.



\### Settings Components



\- Enable Banwave Monitor.

\- Auto Disconnect.

\- Auto Reconnect.

\- Minimum Threshold.

\- Maximum Threshold.

\- Recovery Cooldown.

\- Current Monitoring Status.

\- Backend Connection Status.

\- Current Player Drop Percentage.



\### Slider Specification



| Property | Value |

|---|---|

| Minimum default | 0.00% |

| Maximum default | 0.60% |

| Slider range | 0.00% – 0.60% |

| Slider step | 0.01% |

| Display precision | 2 decimals |



Minimum harus lebih kecil daripada maximum.



Nilai aktual yang ditampilkan tetap boleh melebihi 0.60%.



Pastikan 0.60% tidak diproses sebagai 60%.



Simpan konfigurasi menggunakan existing Zephyr configuration manager.



Ikuti existing theme, spacing, typography, dan UI components Zephyr.



\## 11. Connection Management



Integrasikan dengan existing bot manager dan reconnect system.



Minimum dan maximum merupakan batas konfigurasi pengguna. Jelaskan metric yang digunakan oleh masing-masing threshold dan jangan mencampur player drop dengan suspension rate.



Connection management harus menggunakan state machine yang konsisten dan hanya menggunakan data backend yang valid.



Requirements:



\- Prevent disconnect/reconnect loops.

\- Prevent concurrent reconnect jobs.

\- Respect manual disconnect.

\- Respect manually stopped bots.

\- Respect account suspension status.

\- Respect server restrictions.

\- Never reconnect suspended accounts.

\- Never interpret unavailable monitoring as recovery.

\- Provide manual resume.

\- Persist applicable settings.



Automatic recovery hanya boleh dijalankan untuk koneksi yang masih eligible setelah pemulihan layanan terverifikasi, sesuai existing reconnect policy dan recovery cooldown.



Jangan membuat mekanisme bypass suspension atau mengklaim bahwa fitur ini menjamin akun terhindar dari penindakan.



\## 12. Discord Webhook Integration



Backend harus mengirimkan global monitoring logs melalui Discord webhook.



Gunakan webhook URL yang diberikan oleh project owner melalui environment variable:



```env

ZEPHYR\_BANWAVE\_WEBHOOK\_URL=

```



Webhook URL tidak boleh di-hardcode ke client, source code, repository, ataupun binary.



Webhook delivery dilakukan melalui backend Go, bukan langsung dari setiap bot.



\### Log Format



```text

\[Banwave] Suspected +0.14% (90123 -> 90000)



\[Banwave] Suspected +0.72% (89800 -> 89150)



\[Suspension] 25 unique suspensions observed



\[World Nuke] 12 unique world nukes observed



\[Server] Unavailable



\[Server] Recovered (85421 players online)



\[Monitor] Insufficient telemetry



\[Monitor] Global monitoring restored

```



Gunakan plain-text messages yang ringkas.



Gunakan label Banwave hanya ketika terdapat bukti pendukung yang memadai. Jika tidak, gunakan label Player Drop.



Requirements:



\- Two decimal precision.

\- Significant change filtering.

\- Message deduplication.

\- Notification cooldown.

\- Discord rate-limit handling.

\- Bounded retry with backoff.

\- No duplicate outage alerts.

\- No webhook spam from individual bots.

\- No fake production statistics.



Webhook failure tidak boleh mengganggu monitoring engine atau license server.



\## 13. Database



Gunakan existing backend database.



Simpan:



\- Aggregated player count history.

\- Unique suspension events.

\- Unique world nuke events.

\- Monitoring incidents.

\- Server status transitions.

\- Telemetry freshness metadata.



Implementasikan data retention dan automatic cleanup.



Gunakan migration yang kompatibel dengan existing license database.



Jangan menghapus, mereset, atau merusak existing license data.



\## 14. Performance Requirements



\- Lightweight CPU usage.

\- Minimal network overhead.

\- Non-blocking UI.

\- Non-blocking game networking.

\- Thread-safe event processing.

\- Asynchronous backend requests.

\- Bounded memory usage.

\- Minimal database writes.

\- Reusable backend connections.

\- No unnecessary dependencies.

\- Graceful backend failure handling.



Fitur monitoring tidak boleh mengganggu performa utama Zephyr maupun existing license authentication.



\## 15. Required Tests



| Scenario | Expected Result |

|---|---|

| Multiple clients reporting | Data aggregated correctly |

| Duplicate suspension events | Counted once |

| Duplicate world nuke events | Counted once |

| Player count 90123 to 90000 | 0.14% drop |

| Player count suddenly zero | Unavailable, not 100% banwave |

| Normal player fluctuations | No false banwave alert |

| All telemetry sensors offline | Insufficient data |

| Server recovery | Fresh baseline |

| Backend API offline | Client remains stable |

| Invalid telemetry | Rejected or excluded |

| Slider boundaries | Correct decimal precision |

| Manual bot stop | No unexpected reconnect |

| Suspended account | No reconnect attempt |

| Webhook rate limited | Handled gracefully |

| Application restart | Settings preserved |



Gunakan synthetic telemetry dan authorized test environments.



Jangan melakukan pengujian yang melanggar server restrictions.



\## 16. VPS Deployment



Setelah implementasi selesai, deploy perubahan backend ke existing production VPS.



Agent wajib:



1\. Inspect existing deployment configuration.

2\. Identify VPS connection details from authorized existing configuration.

3\. Inspect existing service manager, Docker setup, atau deployment scripts.

4\. Verify database migration compatibility.

5\. Backup existing production database dan konfigurasi.

6\. Build updated Go backend.

7\. Configure webhook environment variable securely.

8\. Deploy updated backend menggunakan existing deployment method.

9\. Restart atau reload service yang relevan.

10\. Verify backend health.

11\. Verify existing license authentication.

12\. Verify existing Discord bot functionality.

13\. Verify monitoring API.

14\. Verify Discord webhook delivery.

15\. Inspect production logs.

16\. Roll back apabila deployment gagal.



Jangan membuat VPS baru atau mengganti existing infrastructure tanpa kebutuhan.



Jangan expose secret ke Git, terminal output, documentation, atau client binary.



Jika akses VPS, credential, atau deployment authorization tidak tersedia, dokumentasikan blocker tersebut. Jangan mengarang bahwa deployment berhasil.



\## 17. Build \& Deliverables



Deliverables wajib:



\- Updated Zephyr client source code.

\- Updated Go backend source code.

\- Updated Discord integration.

\- Database migrations jika diperlukan.

\- Working Settings integration.

\- Production-ready Zephyr executable.

\- Deployed backend pada existing VPS apabila akses tersedia.

\- Updated documentation.

\- Build and test report.



Gunakan existing production build configuration Zephyr.



Pastikan tidak ada regression pada fitur existing.



\## 18. Agent Execution Rules



You are responsible for completing the implementation end-to-end.



Do not stop after analysis, planning, or partial implementation.



Maintain an implementation checklist and update it after completing each task.



If a task is blocked, document the blocker and continue with other independent tasks.



Before declaring completion:



\- Review all modified files.

\- Run relevant tests.

\- Run production builds.

\- Verify client-backend integration.

\- Verify webhook delivery.

\- Verify production deployment where authorized.

\- Check for regressions.

\- Remove temporary debug code.

\- Remove mock production data.



Do not invent packets, log formats, server mechanics, deployment credentials, or test results.



Do not perform unrelated refactoring.



Do not claim success without verification.



\## 19. Definition of Done



Project dianggap selesai apabila:



\- Zephyr berhasil terhubung dengan existing backend API.

\- Telemetry dari beberapa client berhasil diagregasi.

\- Duplicate events ditangani dengan benar.

\- Monitoring statistics tampil di Zephyr Settings.

\- Minimum dan maximum sliders bekerja.

\- User settings tersimpan.

\- Server outage tidak menghasilkan false 100% banwave.

\- Invalid dan stale data ditangani dengan benar.

\- Discord webhook logs berhasil dikirim.

\- Connection lifecycle tidak mengalami reconnect loop.

\- Existing license server tetap berfungsi.

\- Existing Discord bot tetap berfungsi.

\- Production build berhasil.

\- Backend deployment telah diverifikasi apabila akses tersedia.



The final result must be a working integrated feature, not a demonstration or unfinished prototype.



Prioritize correctness, simplicity, reliability, performance, and maintainability.

