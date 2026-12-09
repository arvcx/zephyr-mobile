-- walk-right-left.lua — gerak 5 tile ke kanan, lalu 5 tile ke kiri.
--
-- Pakai moveTile(x, y) dengan tile absolut: dibaca dari posisi bot sekarang,
-- jadi tidak masalah bot mulai di mana. Tiap langkah diselingi sleep supaya
-- pacer server tidak menolak; tap langkah yang ditolak (rate limited) diulang.

local STEPS = 5
local STEP_MS = 550   -- lebih lambat dari pacer walk (500ms) supaya lolos

local bot = getBot()
if bot == nil then
    log("no bot bound to this script")
    return
end

-- Tunggu sampai bot benar-benar di dalam world.
local waited = 0
while not bot:isInWorld() do
    if waited > 30000 then
        log("bot tidak masuk world, berhenti")
        return
    end
    sleep(500)
    waited = waited + 500
end

-- Jalan satu tile secara absolut; ulang kalau ditolak pacer.
local function stepTo(tx, ty, label)
    for attempt = 1, 6 do
        local ok, err = bot:moveTile(tx, ty)
        if ok then
            log(string.format("%s -> (%d,%d)", label, tx, ty))
            return
        end
        -- Rate limited: tunggu lalu coba lagi. Kegagalan lain juga kita ulang,
        -- tidak ada salahnya untuk gerak sederhana ini.
        sleep(400)
    end
    log(string.format("%s gagal ke (%d,%d)", label, tx, ty))
end

-- Baca posisi awal dari bot.
local baseX = bot.x
local baseY = bot.y
log(string.format("mulai di (%d,%d)", baseX, baseY))

-- Kanan 5 tile.
for i = 1, STEPS do
    stepTo(baseX + i, baseY, "kanan")
    sleep(STEP_MS)
end

-- Kiri 5 tile, balik ke posisi awal.
for i = STEPS, 1, -1 do
    stepTo(baseX + i - 1, baseY, "kiri")
    sleep(STEP_MS)
end

log(string.format("selesai di (%d,%d)", bot.x, bot.y))
