//simAccumulator += dt;
//while (simAccumulator >= FIXED_DT) {
//    simAccumulator -= FIXED_DT;
//
//    const float speed = (dashRemaining > 0.0f) ? 520.0f : 200.0f;
//    predX = std::clamp(predX + dx * speed * FIXED_DT, 24.0f, 776.0f);
//    predY = std::clamp(predY + dy * speed * FIXED_DT, 80.0f, 576.0f);
//
//    uint32_t seq = ++inputSeq;
//    unacked.push_back({ seq, dx, dy, FIXED_DT, dashRemaining > 0.0f });
//
//    Writer w;
//    w.u32(seq);
//    w.f32(dx);
//    w.f32(dy);
//    w.u8(dashPressed);
//    auto pkt = encodeFrame(OP_INPUT_CMD, w.bytes());
//    asio::error_code ec;
//    asio::write(sock, asio::buffer(pkt), ec);
//}