// Protocol layer: variant encoding, packet framing and update parsing.

#include "Protocol/GamePacket.hpp"
#include "Protocol/GameUpdatePacket.hpp"
#include "Protocol/Serialization.hpp"
#include "Protocol/Variant.hpp"
#include "Protocol/VariantList.hpp"
#include "TestHarness.hpp"

#include <array>
#include <limits>

using namespace zephyr::protocol;

LUM_TEST(Variant, scalarRoundTrip) {
    const VariantList list{Variant(int32_t{-7}), Variant("hello"), Variant::makeDouble(2.5),
                           Variant::makeUnsigned(70000), Variant::makeSigned(-70000),
                           Variant::makeUnsignedWord(1234), Variant::makeSignedWord(-1234)};

    ByteWriter writer;
    for (const Variant& value : list) {
        value.serialize(writer);
    }

    ByteReader reader(writer.buffer());
    for (const Variant& expected : list) {
        Result<Variant> parsed = Variant::parse(reader);
        LUM_CHECK(!parsed.hasError());
        LUM_CHECK_EQ(parsed.value(), expected);
    }
}

LUM_TEST(Variant, refusesNestingDeepEnoughToOverflowTheStack) {
    // A list tag at every level: three bytes per level, so a packet of these
    // used to recurse once per level until the stack was gone. It has to be an
    // error, not a crash. The first byte is the type of the value itself.
    std::vector<uint8_t> payload;
    payload.push_back(static_cast<uint8_t>(Variant::kList));
    for (int i = 0; i < 2000; ++i) {
        payload.push_back(0x01);                      // count: one entry
        payload.push_back(0x00);                      // entry index
        payload.push_back(static_cast<uint8_t>(Variant::kList));  // the entry is another list
    }
    ByteReader reader(payload);
    const Result<Variant> parsed = Variant::parse(reader);
    LUM_CHECK(parsed.hasError());
    LUM_CHECK_EQ(static_cast<int>(parsed.error().code()),
                 static_cast<int>(zephyr::core::ErrorCode::PACKET_INVALID_TYPE));

    // One level inside the limit is still an ordinary nested list.
    ByteWriter writer;
    VariantList inner;
    inner.push_back(Variant(uint32_t{7}));
    Variant::makeList(inner).serialize(writer);
    ByteReader shallow(writer.buffer());
    const Result<Variant> ok = Variant::parse(shallow);
    LUM_CHECK(!ok.hasError());
    LUM_CHECK_EQ(ok.value().asList().values().front().asUInt(), 7u);
}

LUM_TEST(Variant, rejectsTruncatedScalars) {
    for (const auto type : {Variant::kInt32, Variant::kUInt32, Variant::kFloat32}) {
        const std::array<uint8_t, 3> payload{type, 1, 2};
        ByteReader reader(payload);
        const auto parsed = Variant::parse(reader);
        LUM_CHECK(parsed.hasError());
        if (parsed.hasError()) {
            LUM_CHECK_EQ(parsed.error().code(), zephyr::core::ErrorCode::PACKET_TRUNCATED);
        }
    }
}

LUM_TEST(Variant, typeTags) {
    // The tags are the game's numbers, agreed by GrowNest and GTPS. Several
    // local widths collapse onto the same tag because the wire has no width:
    // 1 float, 2 string, 3 vec2, 4 vec3, 5 u32, 9 i32.
    LUM_CHECK_EQ(Variant(int32_t{1}).type(), Variant::kInt32);
    LUM_CHECK_EQ(Variant("x").type(), Variant::kString);
    LUM_CHECK_EQ(Variant(1.0f).type(), Variant::kFloat32);
    LUM_CHECK_EQ(Variant(Vec2{1.0f, 2.0f}).type(), Variant::kVector2);
    LUM_CHECK_EQ(Variant(Vec3{1.0f, 2.0f, 3.0f}).type(), Variant::kVector3);
    LUM_CHECK_EQ(Variant::makeDouble(1.0).type(), Variant::kFloat32);
    LUM_CHECK_EQ(Variant::makeUnsigned(1).type(), Variant::kUInt32);
    LUM_CHECK_EQ(Variant::makeSigned(1).type(), Variant::kInt32);
    LUM_CHECK_EQ(Variant::makeUnsignedWord(1).type(), Variant::kUInt32);
    LUM_CHECK_EQ(Variant::makeSignedWord(1).type(), Variant::kInt32);
    LUM_CHECK_EQ(Variant(uint8_t{3}).type(), Variant::kUInt32);

    // The literal numbers, so a renumbering cannot pass silently.
    LUM_CHECK_EQ(static_cast<int>(Variant::kFloat32), 1);
    LUM_CHECK_EQ(static_cast<int>(Variant::kString), 2);
    LUM_CHECK_EQ(static_cast<int>(Variant::kVector2), 3);
    LUM_CHECK_EQ(static_cast<int>(Variant::kVector3), 4);
    LUM_CHECK_EQ(static_cast<int>(Variant::kUInt32), 5);
    LUM_CHECK_EQ(static_cast<int>(Variant::kInt32), 9);
}

LUM_TEST(Variant, entryCarriesItsIndexByte) {
    // Every entry of a list is preceded by its own index byte, and the list
    // itself is counted in a single byte. Both come from the game's format.
    VariantList list{Variant("a"), Variant(int32_t{7})};
    ByteWriter writer;
    list.serialize(writer);
    const std::vector<uint8_t> bytes = writer.take();

    LUM_CHECK_EQ(bytes.size(), static_cast<size_t>(1 + (1 + 1 + 4 + 1) + (1 + 1 + 4)));
    LUM_CHECK_EQ(static_cast<int>(bytes[0]), 2);  // count
    LUM_CHECK_EQ(static_cast<int>(bytes[1]), 0);  // entry 0 index
    LUM_CHECK_EQ(static_cast<int>(bytes[2]), Variant::kString);
    LUM_CHECK_EQ(static_cast<int>(bytes[3]), 1);  // the string's u32 length
    LUM_CHECK_EQ(static_cast<int>(bytes[7]), 'a');
    LUM_CHECK_EQ(static_cast<int>(bytes[8]), 1);  // entry 1 index
    LUM_CHECK_EQ(static_cast<int>(bytes[9]), Variant::kInt32);
}

LUM_TEST(Variant, vec2AndVec3RoundTrip) {
    for (const Variant& value :
         {Variant(Vec2{1.5f, -2.25f}), Variant(Vec3{1.0f, 2.0f, 3.0f})}) {
        VariantList list{value};
        ByteWriter writer;
        list.serialize(writer);
        ByteReader reader(writer.buffer());
        const Result<VariantList> parsed = VariantList::parse(reader);
        LUM_CHECK(!parsed.hasError());
        LUM_CHECK_EQ(parsed.value().at(0), value);
    }
}

LUM_TEST(Variant, nestedList) {
    VariantList inner{Variant(int32_t{1}), Variant(int32_t{2})};
    VariantList outer{Variant("tag"), Variant::makeList(inner)};

    ByteWriter writer;
    Variant::makeList(outer).serialize(writer);

    ByteReader reader(writer.buffer());
    Result<Variant> parsed = Variant::parse(reader);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK(parsed.value().isList());
    LUM_CHECK_EQ(parsed.value().asList().size(), size_t{2});
    LUM_CHECK_EQ(parsed.value().asList()[0], Variant("tag"));
    LUM_CHECK_EQ(parsed.value().asList()[1].asList().size(), size_t{2});
}

LUM_TEST(Variant, longStringSurvives) {
    const std::string text(5000, 'z');
    ByteWriter writer;
    Variant(text).serialize(writer);
    ByteReader reader(writer.buffer());
    Result<Variant> parsed = Variant::parse(reader);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().asString(), text);
}

LUM_TEST(Variant, rejectsOversizedString) {
    // A hostile length prefix must not turn into a huge allocation.
    ByteWriter writer;
    writer.writeU8(Variant::kString);
    writer.writeU32(0xFFFFFFFFu);
    ByteReader reader(writer.buffer());
    Result<Variant> parsed = Variant::parse(reader);
    LUM_CHECK(parsed.hasError());
}

LUM_TEST(GamePacket, buildAndParse) {
    VariantList payload{Variant("hello"), Variant(int32_t{42})};

    GamePacket packet(netid::ServerHello, {});
    LUM_CHECK(packet.setVariantList(payload).isOk());

    const std::vector<uint8_t> frame = packet.serialize();
    // A frame is a u32 message type followed by the payload. The old framing
    // wrote a length prefix here, which nothing the game sends begins with.
    LUM_CHECK(frame.size() >= sizeof(uint32_t));
    LUM_CHECK_EQ(static_cast<uint32_t>(frame[0]), netid::ServerHello);

    Result<GamePacket> parsed = GamePacket::parse(frame);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().netId(), netid::ServerHello);

    Result<VariantList> decoded = parsed.value().asVariantList();
    LUM_CHECK(!decoded.hasError());
    LUM_CHECK_EQ(decoded.value().size(), size_t{2});
    LUM_CHECK_EQ(decoded.value()[0], Variant("hello"));
    LUM_CHECK_EQ(decoded.value()[1], Variant(int32_t{42}));
}

LUM_TEST(GamePacket, rejectsUnencodableVariantsWithoutReplacingThePayload) {
    GamePacket packet(netid::ServerHello, {});
    VariantList values;
    values.resize(255);
    LUM_CHECK(packet.setVariantList(values).isOk());
    const auto original = packet.payload();
    const auto decoded = packet.asVariantList();
    LUM_CHECK(!decoded.hasError());
    if (!decoded.hasError()) LUM_CHECK_EQ(decoded.value().size(), 255u);

    values.resize(256);
    LUM_CHECK(!packet.setVariantList(values).isOk());
    LUM_CHECK(!packet.setVariantList({Variant::makeList(std::move(values))}).isOk());
    LUM_CHECK(!packet.setVariantList({Variant(std::string(kMaxStringLength + 1, 'x'))}).isOk());
    Variant nested;
    for (int depth = 0; depth <= kMaxVariantDepth; ++depth) {
        VariantList next;
        next.push_back(std::move(nested));
        nested = Variant::makeList(std::move(next));
    }
    LUM_CHECK(!packet.setVariantList({std::move(nested)}).isOk());
    LUM_CHECK(packet.payload() == original);
}

LUM_TEST(GamePacket, textIsNulTerminated) {
    // Text frames are a message type, the bytes, and a NUL. The de-framer
    // measures them by finding that NUL, which is why the length prefix the old
    // framing relied on is not needed.
    const GamePacket packet = GamePacket::makeText(netid::Text, "protocol|227");
    const std::vector<uint8_t> frame = packet.serialize();
    constexpr size_t kBodyLength = 12;  // "protocol|227"
    LUM_CHECK_EQ(frame.size(), 4 + kBodyLength + 1);
    LUM_CHECK_EQ(frame.back(), uint8_t{0});
    LUM_CHECK_EQ(packet.asText(), std::string("protocol|227"));
}

LUM_TEST(GamePacket, deframerReassemblesFragments) {
    // Text frames are self delimiting on the wire, so a byte-at-a-time TCP
    // stream can be de-framed without any length prefix.
    const GamePacket first = GamePacket::makeText(netid::Text, "streamed");
    const GamePacket second = GamePacket::makeText(netid::GameMessage, "second");

    const std::vector<uint8_t> firstBytes = first.serialize();
    const std::vector<uint8_t> secondBytes = second.serialize();

    GamePacket::Deframer deframer;
    std::vector<GamePacket> received;
    const auto drain = [&deframer, &received] {
        GamePacket out;
        while (deframer.next(out)) {
            received.push_back(out);
        }
    };

    for (const uint8_t byte : firstBytes) {
        deframer.append(std::span<const uint8_t>(&byte, 1));
        drain();
    }
    for (const uint8_t byte : secondBytes) {
        deframer.append(std::span<const uint8_t>(&byte, 1));
        drain();
    }

    LUM_CHECK_EQ(received.size(), size_t{2});
    LUM_CHECK_EQ(received[0].netId(), netid::Text);
    LUM_CHECK_EQ(received[0].asText(), std::string("streamed"));
    LUM_CHECK_EQ(received[1].netId(), netid::GameMessage);
    LUM_CHECK_EQ(received[1].asText(), std::string("second"));
    LUM_CHECK_EQ(deframer.buffered(), size_t{0});
}

LUM_TEST(GamePacket, deframerSplitsTwoFramesFromOneRead) {
    // Both frames arrive in a single read, which is the normal case on a
    // socket. Without a length prefix this only works if the NUL terminated
    // text of the first frame is measured correctly.
    const GamePacket first = GamePacket::makeText(netid::Text, "one");
    const GamePacket second = GamePacket::makeText(netid::Text, "two");

    std::vector<uint8_t> joined = first.serialize();
    const std::vector<uint8_t> secondBytes = second.serialize();
    joined.insert(joined.end(), secondBytes.begin(), secondBytes.end());

    GamePacket::Deframer deframer;
    deframer.append(joined);

    std::vector<GamePacket> received;
    GamePacket out;
    while (deframer.next(out)) {
        received.push_back(out);
    }
    LUM_CHECK_EQ(received.size(), size_t{2});
    LUM_CHECK_EQ(received[0].asText(), std::string("one"));
    LUM_CHECK_EQ(received[1].asText(), std::string("two"));
}

LUM_TEST(GamePacket, deframerMeasuresGameUpdateByItsOwnSizeField) {
    // A game update declares its extra data size at offset 52 of its 56 byte
    // header, so the de-framer reads the total frame length from the payload
    // itself (AGENTS.md 5.5).
    GameUpdatePacket update;
    update.setPacketType(packetType::kState);
    update.setIntX(10);
    update.setIntY(20);
    const std::vector<uint8_t> extra{0x01, 0x02, 0x03, 0x04};
    update.setExtraData(extra);
    const GamePacket frame = update.toPacket();

    GamePacket::Deframer deframer;
    deframer.append(frame.serialize());
    GamePacket out;
    LUM_CHECK(deframer.next(out));
    LUM_CHECK_EQ(out.netId(), netid::GameUpdatePacket);

    const Result<GameUpdatePacket> parsed = GameUpdatePacket::fromPacket(out);
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().packetType(), packetType::kState);
    LUM_CHECK_EQ(parsed.value().extraData().size(), extra.size());
    LUM_CHECK(!deframer.next(out));
    LUM_CHECK_EQ(deframer.buffered(), size_t{0});
}

LUM_TEST(GamePacket, deframerDropsGarbage) {
    const GamePacket packet = GamePacket::makeText(netid::Text, "x");
    const std::vector<uint8_t> bytes = packet.serialize();

    GamePacket::Deframer deframer;
    // Bytes that cannot be the start of any frame must not cost the frame
    // behind them: the de-framer resynchronises one byte at a time.
    const std::array<uint8_t, 3> noise{0xAA, 0xBB, 0xCC};
    deframer.append(noise);

    GamePacket out;
    LUM_CHECK(!deframer.next(out));

    deframer.append(bytes);
    LUM_CHECK(deframer.next(out));
    LUM_CHECK_EQ(out.netId(), netid::Text);
    LUM_CHECK_EQ(out.asText(), std::string("x"));
    LUM_CHECK(deframer.dropped() > 0);
    LUM_CHECK(!deframer.next(out));
    LUM_CHECK_EQ(deframer.buffered(), size_t{0});
}

LUM_TEST(GameUpdate, parsesTheBinaryHeader) {
    // A GameUpdatePacket is a fixed 56 byte header followed by an extra data
    // block; this builds one by hand so the layout is checked against the
    // documented offsets rather than against the serialiser.
    VariantList data;
    data.push_back(Variant("OnConsoleMessage"));
    data.push_back(Variant("action|say\nmsg|hi\n"));

    ByteWriter extra;
    data.serialize(extra);

    ByteWriter writer;
    writer.writeU8(packetType::kCallFunction);
    writer.writeU8(0x2A);        // object type
    writer.writeU8(0x10);        // jump count
    writer.writeU8(0x20);        // animation type
    writer.writeI32(-7);          // net id
    writer.writeI32(11);          // target net id
    writer.writeU32(0x00000400);  // flags
    writer.writeF32(1.5f);        // float variable
    writer.writeU32(99);          // value
    writer.writeF32(64.0f);       // vector x
    writer.writeF32(96.0f);       // vector y
    writer.writeF32(0.25f);
    writer.writeF32(0.5f);
    writer.writeF32(0.75f);       // particle rotation
    writer.writeI32(4);           // tile x
    writer.writeI32(5);           // tile y
    writer.writeU32(static_cast<uint32_t>(extra.size()));
    writer.writeBytes(extra.buffer());

    Result<GameUpdatePacket> parsed = GameUpdatePacket::parse(writer.buffer());
    LUM_CHECK(!parsed.hasError());
    const GameUpdatePacket& value = parsed.value();
    LUM_CHECK_EQ(value.packetType(), packetType::kCallFunction);
    LUM_CHECK_EQ(std::string(packetType::name(value.packetType())), std::string("CALL_FUNCTION"));
    LUM_CHECK_EQ(value.objectType(), uint8_t{0x2A});
    LUM_CHECK_EQ(value.jumpCount(), uint8_t{0x10});
    LUM_CHECK_EQ(value.animationType(), uint8_t{0x20});
    LUM_CHECK_EQ(value.innerNetId(), -7);
    LUM_CHECK_EQ(value.targetNetId(), 11);
    LUM_CHECK(value.has(updateFlags::kPlace));
    LUM_CHECK_EQ(value.value(), 99u);
    LUM_CHECK_NEAR(value.vectorX(), 64.0, 0.01);
    LUM_CHECK_NEAR(value.vectorY(), 96.0, 0.01);
    LUM_CHECK_EQ(value.intX(), 4);
    LUM_CHECK_EQ(value.intY(), 5);
    // Positions arrive in world pixels; the tile accessors divide them down.
    LUM_CHECK_EQ(value.tileX(), 2);
    LUM_CHECK_EQ(value.tileY(), 3);
    LUM_CHECK_EQ(value.functionName(), std::string("OnConsoleMessage"));
    LUM_CHECK_EQ(pipeValue(value.functionPayload(), "msg"), std::string("hi"));
}

LUM_TEST(GameUpdate, rawExtraDataIsNotDecodedAsAVariantList) {
    // SendMapData puts the world blob in the extra data block. Reading it as a
    // variant list must fail quietly rather than produce nonsense.
    ByteWriter writer;
    writer.writeU8(packetType::kMapData);
    for (int i = 1; i < 52; ++i) {
        writer.writeU8(0);
    }
    writer.writeU32(8);
    writer.writeU32(0x19);   // map version, which is not a valid variant tag
    writer.writeU32(0);
    writer.writeU16(0);

    Result<GameUpdatePacket> parsed = GameUpdatePacket::parse(writer.buffer());
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().extraData().size(), size_t{8});
    LUM_CHECK(parsed.value().objectData().empty());
}

LUM_TEST(GameUpdate, inventoryDeltaIgnoresUnusedExtraLength) {
    GameUpdatePacket delta;
    delta.setPacketType(packetType::kModifyItemInventory);
    delta.setFlags(updateFlags::kNone);
    delta.setValue(2);
    delta.setJumpCount(3);
    ByteWriter writer;
    delta.serialize(writer);
    auto data = writer.take();
    data[52] = 99;
    const auto parsed = GameUpdatePacket::parse(data);
    LUM_CHECK(!parsed.hasError());
    if (!parsed.hasError()) {
        LUM_CHECK_EQ(parsed.value().jumpCount(), uint8_t{3});
        LUM_CHECK(parsed.value().extraData().empty());
    }
}

LUM_TEST(GameUpdate, rejectsTruncatedPayloads) {
    // Less than a header.
    Result<GameUpdatePacket> tiny = GameUpdatePacket::parse(std::span<const uint8_t>{});
    LUM_CHECK(tiny.hasError());
    LUM_CHECK_EQ(tiny.error().code(), zephyr::core::ErrorCode::PACKET_TRUNCATED);

    // A header that promises more extra data than the frame carries.
    ByteWriter writer;
    for (int i = 0; i < 52; ++i) {
        writer.writeU8(0);
    }
    writer.writeU32(64);   // extra data size
    Result<GameUpdatePacket> lying = GameUpdatePacket::parse(writer.buffer());
    LUM_CHECK(lying.hasError());
    LUM_CHECK_EQ(lying.error().code(), zephyr::core::ErrorCode::PACKET_TRUNCATED);
}

LUM_TEST(GameUpdate, buildersRoundTripThroughPacket) {
    const GameUpdatePacket update = GameUpdatePacket::playerUpdate(7, 3200.0f, 6400.0f, 2);
    const GamePacket packet = update.toPacket();
    const std::vector<uint8_t> frame = packet.serialize();

    Result<GamePacket> parsedPacket = GamePacket::parse(frame);
    LUM_CHECK(!parsedPacket.hasError());

    Result<GameUpdatePacket> parsed = GameUpdatePacket::fromPacket(parsedPacket.value());
    LUM_CHECK(!parsed.hasError());
    LUM_CHECK_EQ(parsed.value().packetType(), packetType::kState);
    LUM_CHECK_EQ(parsed.value().actorNetId(), 7);
    LUM_CHECK_NEAR(parsed.value().vectorX(), 3200.0, 0.01);
    LUM_CHECK_NEAR(parsed.value().vectorY(), 6400.0, 0.01);
    // `value` is 0, not the moving frame: Mori's walk sends a State packet with
    // WALK|STANDING, a -1 tile and `..Default::default()`, and the fourth
    // argument became the facing hint (`< 0` sets FACING_LEFT) rather than a
    // value the server reads. The old expectation here pinned the version that
    // put the frame in `value` and never moved the bot.
    LUM_CHECK_EQ(parsed.value().value(), 0u);
    LUM_CHECK(!parsed.value().has(updateFlags::kFacingLeft));
    // The -1 tile is what says "no tile interaction"; tileX() is derived from the
    // vector, so it reads the walked-to tile instead.
    LUM_CHECK_EQ(parsed.value().intX(), -1);
    LUM_CHECK_EQ(parsed.value().intY(), -1);
    LUM_CHECK_EQ(parsed.value().tileX(), 100);
    LUM_CHECK_EQ(parsed.value().tileY(), 200);
    LUM_CHECK(parsed.value().has(updateFlags::kWalk));
    LUM_CHECK(parsed.value().has(updateFlags::kStanding));

    const GameUpdatePacket left = GameUpdatePacket::playerUpdate(7, 3200.0f, 6400.0f, -1);
    const GameUpdatePacket leftParsed =
        GameUpdatePacket::fromPacket(left.toPacket()).value();
    LUM_CHECK(leftParsed.has(updateFlags::kFacingLeft));
}

LUM_TEST(GameUpdate, tileChangeRequestCarriesFacingNotActionFlags) {
    // No PUNCH/PLACE/STANDING on this half -- those travel on the State packet
    // that follows. The one flag it does carry is the facing bit: the retail
    // client sends 0x10 here whenever the player faces left.
    const GameUpdatePacket request =
        GameUpdatePacket::tileChangeRequest(320.0f, 640.0f, 10, 20, 258);
    LUM_CHECK_EQ(request.packetType(), packetType::kTileChangeRequest);
    LUM_CHECK_EQ(request.flags(), updateFlags::kNone);
    LUM_CHECK_EQ(request.value(), 258u);
    LUM_CHECK_EQ(request.intX(), 10);
    LUM_CHECK_EQ(request.intY(), 20);
    LUM_CHECK_NEAR(request.vectorX(), 320.0, 0.01);
    LUM_CHECK_NEAR(request.vectorY(), 640.0, 0.01);

    const GameUpdatePacket left =
        GameUpdatePacket::tileChangeRequest(320.0f, 640.0f, 5, 20, 258, true);
    LUM_CHECK(left.has(updateFlags::kFacingLeft));
    LUM_CHECK(!left.has(updateFlags::kPlace));
    LUM_CHECK(!left.has(updateFlags::kPunch));
    LUM_CHECK(!left.has(updateFlags::kTileChange));
    LUM_CHECK(!left.has(updateFlags::kStanding));
}

LUM_TEST(GameUpdate, tileActionStateCarriesTheActionFlags) {
    // A place: `itemId` is the item being put down, so the State packet's value
    // carries it and the flags are kTileChange|kPlace|kStanding (0xC20 live).
    const GameUpdatePacket place =
        GameUpdatePacket::tileActionState(320.0f, 640.0f, 10, 20, 258, false, false);
    LUM_CHECK_EQ(place.packetType(), packetType::kState);
    LUM_CHECK(place.has(updateFlags::kTileChange));
    LUM_CHECK(place.has(updateFlags::kPlace));
    LUM_CHECK(place.has(updateFlags::kStanding));
    LUM_CHECK(!place.has(updateFlags::kPunch));
    LUM_CHECK(!place.has(updateFlags::kFacingLeft));
    LUM_CHECK_EQ(place.value(), 258u);

    // A punch: the acting item is the fist, and the value is 0 because nothing is
    // placed (0xA20 live). Sending the item id here marks the tile as changed
    // with no item, which is what the old builder did.
    const GameUpdatePacket punch =
        GameUpdatePacket::tileActionState(640.0f, 640.0f, 5, 20, 18, true, true);
    LUM_CHECK(punch.has(updateFlags::kPunch));
    LUM_CHECK(punch.has(updateFlags::kStanding));
    LUM_CHECK(punch.has(updateFlags::kFacingLeft));
    LUM_CHECK(!punch.has(updateFlags::kPlace));
    LUM_CHECK_EQ(punch.value(), 0u);
}

LUM_TEST(GameUpdate, placeAndPunchFieldsMatchTheLuciferPnbCapture) {
    const auto place = GameUpdatePacket::tileAction(550.0f, 738.0f, 16, 23, 880, false);
    LUM_CHECK(place.size() >= 2);
    LUM_CHECK_EQ(place[0].packetType(), packetType::kTileChangeRequest);
    LUM_CHECK_EQ(place[0].flags(), 16u);
    LUM_CHECK_EQ(place[0].value(), 880u);
    LUM_CHECK_EQ(place[0].intX(), 16);
    LUM_CHECK_EQ(place[0].intY(), 23);
    LUM_CHECK_EQ(place[1].packetType(), packetType::kState);
    LUM_CHECK_EQ(place[1].flags(), 3120u);
    LUM_CHECK_EQ(place[1].value(), 880u);

    const auto punch = GameUpdatePacket::tileAction(550.0f, 738.0f, 18, 22, 18, true);
    LUM_CHECK_EQ(punch.size(), size_t{2});
    LUM_CHECK_EQ(punch[0].packetType(), packetType::kTileChangeRequest);
    LUM_CHECK_EQ(punch[0].flags(), 0u);
    LUM_CHECK_EQ(punch[0].value(), 18u);
    LUM_CHECK_EQ(punch[1].packetType(), packetType::kState);
    LUM_CHECK_EQ(punch[1].flags(), 2592u);
    LUM_CHECK_EQ(punch[1].value(), 0u);
}

LUM_TEST(GameUpdate, fishActionGeneratesThreePacketsForCastAndFourForReel) {
    // Cast: same 3 packets as placement (gtools click_packet).
    const auto cast = GameUpdatePacket::fishAction(550.0f, 738.0f, 16, 23, 1000, false);
    LUM_CHECK_EQ(cast.size(), size_t{3});
    LUM_CHECK_EQ(cast[0].packetType(), packetType::kTileChangeRequest);
    LUM_CHECK_EQ(cast[0].value(), 1000u);
    LUM_CHECK_EQ(cast[1].packetType(), packetType::kState);
    LUM_CHECK_EQ(cast[1].value(), 1000u);
    LUM_CHECK_EQ(cast[2].packetType(), packetType::kState);
    LUM_CHECK_EQ(cast[2].intX(), -1);
    LUM_CHECK_EQ(cast[2].intY(), -1);

    // Reel: 4 packets (click_packet + extra STANDING state with -1,-1).
    const auto reel = GameUpdatePacket::fishAction(550.0f, 738.0f, 16, 23, 1000, true);
    LUM_CHECK_EQ(reel.size(), size_t{4});
    LUM_CHECK_EQ(reel[3].packetType(), packetType::kState);
    LUM_CHECK_EQ(reel[3].intX(), -1);
    LUM_CHECK_EQ(reel[3].intY(), -1);
    LUM_CHECK_EQ(reel[3].value(), 0u);
    LUM_CHECK(reel[3].has(updateFlags::kStanding));
}

LUM_TEST(GameUpdate, tileActionIsTwoPacketsInOrder) {
    const std::vector<GameUpdatePacket> packets =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 10, 20, 18, true);
    LUM_CHECK_EQ(packets.size(), size_t(2));
    LUM_CHECK_EQ(packets[0].packetType(), packetType::kTileChangeRequest);
    LUM_CHECK_EQ(packets[1].packetType(), packetType::kState);
    LUM_CHECK_EQ(packets[0].value(), 18u);
    LUM_CHECK(packets[1].has(updateFlags::kPunch));

    // Targeting a tile left of the player must set FACING_LEFT, computed from
    // the player's own tile (10) against the target (5).
    const std::vector<GameUpdatePacket> left =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 5, 20, 18, true);
    LUM_CHECK(left[1].has(updateFlags::kFacingLeft));
    const std::vector<GameUpdatePacket> right =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 15, 20, 18, true);
    LUM_CHECK(!right[1].has(updateFlags::kFacingLeft));
}

LUM_TEST(GameUpdate, placeClosesWithTheStandingResetPacket) {
    // The retail 5.61 capture (trace-20261030-145534) closes every placement
    // with a third State: val=0, ix=iy=-1, flags 0x20 facing right / 0x30
    // facing left. The punch carries no reset (and a two-packet punch is
    // accepted -- live 2026-11-05: break works), while the two-packet place is
    // ignored by the server (live 2026-11-05c: break works, place does not).
    const std::vector<GameUpdatePacket> packets =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 12, 20, 2, false);
    LUM_CHECK_EQ(packets.size(), size_t(3));
    LUM_CHECK_EQ(packets[0].value(), 2u);
    LUM_CHECK(packets[1].has(updateFlags::kPlace));
    const GameUpdatePacket& reset = packets[2];
    LUM_CHECK_EQ(reset.packetType(), packetType::kState);
    LUM_CHECK_EQ(reset.value(), 0u);
    LUM_CHECK_EQ(reset.intX(), -1);
    LUM_CHECK_EQ(reset.intY(), -1);
    LUM_CHECK(reset.has(updateFlags::kStanding));
    LUM_CHECK(!reset.has(updateFlags::kPlace));
    LUM_CHECK(!reset.has(updateFlags::kTileChange));

    // Facing left mirrors into the reset (0x30 in the capture).
    const std::vector<GameUpdatePacket> left =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 5, 20, 2, false);
    LUM_CHECK(left[2].has(updateFlags::kFacingLeft));

    // The punch stays two packets.
    const std::vector<GameUpdatePacket> punch =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 12, 20, 18, true);
    LUM_CHECK_EQ(punch.size(), size_t(2));
}

LUM_TEST(GameUpdate, placeAboveCarriesFacingOnAllThreePackets) {
    // A tile directly above the bot (dy = -1, the PnB row): the column is the
    // same, so the target-derived facing is right -- unless the target is the
    // column to the left. Every packet of the trio must agree: this is the
    // shape the retail client sends (type-3 flags 0x10 facing left in the
    // captures), and the hard-coded 0x0 on the request was the one packet
    // that always claimed the other direction.
    const std::vector<GameUpdatePacket> aboveRight =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 10, 19, 2, false);
    LUM_CHECK_EQ(aboveRight.size(), size_t(3));
    LUM_CHECK_EQ(aboveRight[0].flags(), updateFlags::kNone);
    LUM_CHECK(!aboveRight[0].has(updateFlags::kFacingLeft));
    LUM_CHECK(aboveRight[1].has(updateFlags::kPlace));
    LUM_CHECK(!aboveRight[1].has(updateFlags::kFacingLeft));  // 0xC20
    LUM_CHECK(!aboveRight[2].has(updateFlags::kFacingLeft));  // reset 0x20

    const std::vector<GameUpdatePacket> aboveLeft =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 9, 19, 2, false);
    LUM_CHECK_EQ(aboveLeft.size(), size_t(3));
    LUM_CHECK(aboveLeft[0].has(updateFlags::kFacingLeft));  // type-3 0x10
    LUM_CHECK(aboveLeft[1].has(updateFlags::kFacingLeft));  // State 0xC30
    LUM_CHECK(aboveLeft[2].has(updateFlags::kFacingLeft));  // reset 0x30
    LUM_CHECK_EQ(aboveLeft[1].value(), 2u);
    LUM_CHECK_EQ(aboveLeft[2].value(), 0u);
    LUM_CHECK_EQ(aboveLeft[2].intX(), -1);
    LUM_CHECK_EQ(aboveLeft[2].intY(), -1);

    // The punch above stays two packets with the same facing agreement.
    const std::vector<GameUpdatePacket> punchAbove =
        GameUpdatePacket::tileAction(320.0f, 640.0f, 9, 19, 18, true);
    LUM_CHECK_EQ(punchAbove.size(), size_t(2));
    LUM_CHECK(punchAbove[0].has(updateFlags::kFacingLeft));
    LUM_CHECK(punchAbove[1].has(updateFlags::kFacingLeft));
    LUM_CHECK(punchAbove[1].has(updateFlags::kPunch));
    LUM_CHECK_EQ(punchAbove[1].value(), 0u);
}

LUM_TEST(GameUpdate, itemActivateIsAPacketNotATextAction) {
    const GameUpdatePacket wear = GameUpdatePacket::itemActivate(258);
    LUM_CHECK_EQ(wear.packetType(), packetType::kItemActivateRequest);
    LUM_CHECK_EQ(wear.value(), 258u);
}

LUM_TEST(GameUpdate, consoleMessageIsAClientConsoleLineNotChat) {
    // The client's own console line. Chat is a text action
    // (`action|input\n|text|<line>\n`) and is covered by Bot::say, not here: this
    // builder was once wired to chat and nothing a bot said reached the server.
    const GameUpdatePacket line = GameUpdatePacket::consoleMessage("hello", 3);
    LUM_CHECK_EQ(line.packetType(), packetType::kCallFunction);
    LUM_CHECK_EQ(line.functionName(), std::string("OnConsoleMessage"));
    LUM_CHECK_EQ(pipeValue(line.functionPayload(), "msg"), std::string("hello"));
}

LUM_TEST(PipeMap, parsesKeysAndValues) {
    const PipeMap map =
        parsePipeMap("spawn|avatar\nnetID|42\nname|Arv \ncountry|id\n");
    LUM_CHECK_EQ(map.size(), size_t{4});
    LUM_CHECK_EQ(pipeValue(map, "netID"), std::string("42"));
    LUM_CHECK_EQ(pipeValue(map, "name"), std::string("Arv "));
    LUM_CHECK_EQ(pipeInt(map, "netID", -1), 42);
    LUM_CHECK_EQ(pipeUInt(map, "netID", 0), 42u);
    LUM_CHECK_EQ(pipeInt(map, "missing", -1), -1);
    // A value that is not a number falls back rather than throwing.
    LUM_CHECK_EQ(pipeInt(map, "name", -1), -1);
    // A pipe map with no bars at all is empty, not a crash.
    LUM_CHECK(parsePipeMap("nothing here").empty());
    LUM_CHECK(parsePipeMap("").empty());
}

LUM_TEST(Serialization, zlibRoundTrip) {
    const std::vector<uint8_t> original(4096, 0x5A);
    ByteWriter writer;
    LUM_CHECK(writer.writeZlibCompressed(original).isOk());

    ByteReader reader(writer.buffer());
    const std::vector<uint8_t> restored = reader.readZlibDecompressed();
    LUM_CHECK_EQ(restored.size(), original.size());
    LUM_CHECK(restored == original);
}

LUM_TEST(Serialization, zlibEncodesEmptyInputAsAValidBlock) {
    ByteWriter writer;
    LUM_CHECK(writer.writeZlibCompressed({}).isOk());
    ByteReader reader(writer.buffer());
    LUM_CHECK(reader.readZlibDecompressed(0).empty());
    LUM_CHECK(!reader.overflowed());
    LUM_CHECK_EQ(reader.remaining(), 0u);
}

LUM_TEST(Serialization, invalidOrOversizedZlibBlocksSetTheReaderError) {
    const std::array<uint8_t, 6> invalid{2, 0, 0, 0, 0x78, 0x9c};
    ByteReader malformed(invalid);
    LUM_CHECK(malformed.readZlibDecompressed().empty());
    LUM_CHECK(malformed.overflowed());

    ByteWriter writer;
    LUM_CHECK(writer.writeZlibCompressed(std::array<uint8_t, 2>{1, 2}).isOk());
    ByteReader limited(writer.buffer());
    LUM_CHECK(limited.readZlibDecompressed(1).empty());
    LUM_CHECK(limited.overflowed());
}

LUM_TEST(Serialization, zlibRoundTripHandlesLargePayload) {
    // Forces readZlibDecompressed() to grow past its first guess.
    std::vector<uint8_t> original(3u * 1024u * 1024u);
    for (size_t i = 0; i < original.size(); ++i) {
        original[i] = static_cast<uint8_t>(i * 31u);
    }

    ByteWriter writer;
    LUM_CHECK(writer.writeZlibCompressed(original).isOk());
    ByteReader reader(writer.buffer());
    const std::vector<uint8_t> restored = reader.readZlibDecompressed();
    LUM_CHECK_EQ(restored.size(), original.size());
    LUM_CHECK(restored == original);
}

LUM_TEST(Serialization, readerReportsOverflow) {
    const std::vector<uint8_t> truncated{0x01, 0x02};
    ByteReader reader(truncated);
    static_cast<void>(reader.readU32());
    LUM_CHECK(reader.overflowed());
}

LUM_TEST(Serialization, rangeChecksDoNotWrapAtSizeMax) {
    constexpr size_t invalidOffset = std::numeric_limits<size_t>::max();
    ByteWriter writer;
    writer.writeU32(0x01020304);
    const auto original = writer.buffer();
    writer.patchU32(invalidOffset, 0);
    writer.writeBytes(nullptr, 0);
    LUM_CHECK(writer.buffer() == original);

    ByteReader reader(writer.buffer());
    reader.skip(1);
    LUM_CHECK(!reader.has(invalidOffset));
    reader.skip(invalidOffset);
    LUM_CHECK(reader.overflowed());
    LUM_CHECK_EQ(reader.remaining(), 0u);
}

LUM_TEST(GameUpdate, recognisesPlayerChatInsideAConsoleMessage) {
    std::string name;
    std::string message;

    // The shape a chat line arrives in: the game sends `action|input` and the
    // server adds the speaker, so the second `|text|` field is the name.
    LUM_CHECK(parseChatInput("action|input\n|text|Dana|hello there", name, message));
    LUM_CHECK_EQ(name, std::string("Dana"));
    LUM_CHECK_EQ(message, std::string("hello there"));

    // The pipe map split leaves a newline on the value; it is not the message.
    LUM_CHECK(parseChatInput("action|input\r\n|text|Dana|hi\r\n", name, message));
    LUM_CHECK_EQ(name, std::string("Dana"));
    LUM_CHECK_EQ(message, std::string("hi"));

    // A pipe inside the message does not truncate it: only the speaker is read
    // up to the next separator.
    LUM_CHECK(parseChatInput("action|input\n|text|Sam|a|b", name, message));
    LUM_CHECK_EQ(name, std::string("Sam"));
    LUM_CHECK_EQ(message, std::string("a|b"));

    // No `|text|` section means there is no speaker to read, and the whole
    // line is the message (GTBot-JS lands in the same place).
    LUM_CHECK(parseChatInput("action|input", name, message));
    LUM_CHECK(name.empty());
    LUM_CHECK_EQ(message, std::string("action|input"));
    LUM_CHECK(parseChatInput("action|input\n|text|only-a-name", name, message));
    LUM_CHECK(name.empty());

    // A plain console line is not chat, and neither is a refusal.
    LUM_CHECK(!parseChatInput("Welcome to Growtopia", name, message));
    LUM_CHECK(name.empty());
    LUM_CHECK(message.empty());
    LUM_CHECK(!parseChatInput("action|dialog", name, message));
    LUM_CHECK(message.empty());
}

LUM_TEST(GameUpdate, pingReplyMatchesCapturedChallengeAndReach) {
    // Retail capture trace-20261030-145534, lines 136-139. The outer
    // message id and trailing transport NUL are excluded from this header.
    ByteWriter writer;
    GameUpdatePacket::pingReply(223, 121178, 64.0f, 64.0f).serialize(writer);
    std::string hex;
    constexpr char digits[] = "0123456789ABCDEF";
    for (const uint8_t byte : writer.buffer()) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    LUM_CHECK_EQ(hex, std::string(
        "15000000000000001D79ABAA00000000000000005AD90100"
        "0000804200008042000000000000000000000000000000000000000000000000"));
    // Independent capture challenges also reject accidentally hashing a NUL
    // (the login hash has one; this protocol field does not).
    LUM_CHECK_EQ(static_cast<uint32_t>(GameUpdatePacket::pingReply(477, 127723, 64, 64).targetNetId()),
                 0xAAAB81C1u);
    LUM_CHECK_EQ(static_cast<uint32_t>(GameUpdatePacket::pingReply(1299, 398769, 64, 64).targetNetId()),
                 0x556EA4AEu);

    // In-world reply from growtrace-2026-10-18.log: the server character
    // state was 0x8002, velocity 1000, gravity 250. This is a second form.
    GameUpdatePacket inWorld = GameUpdatePacket::pingReply(339, 523039, 64, 64);
    inWorld.setJumpCount(1);
    inWorld.setInnerNetId(0x8002);
    inWorld.setVectorX2(1000.0f);
    inWorld.setVectorY2(250.0f);
    writer.clear();
    inWorld.serialize(writer);
    hex.clear();
    for (const uint8_t byte : writer.buffer()) {
        hex += digits[byte >> 4];
        hex += digits[byte & 15];
    }
    LUM_CHECK_EQ(hex, std::string(
        "1500010002800000437DABAA00000000000000001FFB0700"
        "000080420000804200007A4400007A4300000000000000000000000000000000"));

    const std::vector<uint8_t> frame = inWorld.toPacket().serialize();
    LUM_CHECK_EQ(frame.size(), size_t{61});
    LUM_CHECK_EQ(frame.front(), uint8_t{4});
    LUM_CHECK_EQ(frame.back(), uint8_t{0});
    LUM_CHECK_EQ(std::vector<uint8_t>(frame.begin() + 4, frame.begin() + 60),
                 writer.buffer());
}

LUM_TEST_MAIN()
