//// Canonical 20 Hz Simulation Tick (Hybrid Task.Delay + SpinWait)

//// This implementation uses a combination of Task.Delay for coarse-grained waiting and SpinWait for fine-grained waiting to achieve a more accurate 20 Hz tick rate. The goal is to minimize cumulative clock drift and maintain a consistent update rate for the game simulation.
//using System.Diagnostics;

//var simTask = Task.Run(async () =>
//{
//    const double targetHz = 20.0;
//    const float dt = 1.0f / (float)targetHz; // Exact 0.05s step
//    long freq = Stopwatch.Frequency;
//    long stepTicks = (long)(freq / targetHz);

//    // Leave an ~18ms buffer for Windows' 15.6ms OS timer resolution before spinning
//    // This threshold is chosen to account for the imprecision of Task.Delay on Windows, which has a default timer resolution of approximately 15.6ms. By leaving a buffer, we can use SpinWait to more accurately hit the target tick time.
//    // Play  with this value - if you want to experiment with different thresholds for when to switch from Task.Delay to SpinWait. A smaller threshold may result in more CPU usage due to spinning, while a larger threshold may lead to less accurate tick timing.
//    // at current this consumes ~30% of the thread time spinwaiting, but it is a tradeoff for more accurate tick timing. You can adjust the threshold based on your performance and accuracy requirements.
//    long sleepThresholdTicks = (long)(freq * 0.018);

//    long nextTickTarget = Stopwatch.GetTimestamp();
//    var spin = new SpinWait();

//    try
//    {
//        while (!stoppingToken.IsCancellationRequested)
//        {
//            long now = Stopwatch.GetTimestamp();
//            long remainingTicks = nextTickTarget - now;

//            // If we are ahead of schedule, wait until the next tick target is reached
//            if (remainingTicks > sleepThresholdTicks)
//            {
//                // Bulk wait: yield the thread back to the ThreadPool
//                int sleepMs = (int)((remainingTicks - sleepThresholdTicks) * 1000 / freq);
//                if (sleepMs > 0)
//                    await Task.Delay(sleepMs, stoppingToken);
//                continue;
//            }
//            else if (remainingTicks > 0)
//            {
//                // Fine-grained spin for the final ~1-18ms to hit the exact target timestamp
//                spin.SpinOnce();
//                continue;
//            }

//            // Target reached reset SpinWait and measure actual tick work time
//            spin.Reset();
//            long workStart = Stopwatch.GetTimestamp();
//            tickCount++;

//            // Update player positions based on input and dash state
//            foreach (var s in sessions.Values)
//            {
//                if (s.DashCooldown > 0f) s.DashCooldown = MathF.Max(0f, s.DashCooldown - dt);
//                float speed = 200f;
//                if (s.DashRemaining > 0f)
//                {
//                    s.DashRemaining = MathF.Max(0f, s.DashRemaining - dt);
//                    speed = 520f;
//                }

//                s.X = Math.Clamp(s.X + s.InputDx * speed * dt, 24f, 776f);
//                s.Y = Math.Clamp(s.Y + s.InputDy * speed * dt, 80f, 576f);
//            }

//            // Broadcast OP_SNAPSHOT (0x81) to all sessions
//            var active = sessions.Values.ToList();
//            foreach (var recipient in active)
//            {
//                var body = new List<byte>();
//                WriteU32(body, (uint)tickCount);
//                WriteU32(body, recipient.LastAckSeq);
//                WriteF32(body, 0f); // hazardRadius (used in Week 3)
//                body.Add(0);        // hazardActive
//                WriteU16(body, (ushort)active.Count);

//                foreach (var ent in active)
//                {
//                    WriteU16(body, ent.EntityId);
//                    WriteF32(body, ent.X);
//                    WriteF32(body, ent.Y);
//                    WriteI32(body, ent.Hp);
//                    WriteI32(body, ent.Score);
//                    body.Add((byte)(ent.DashRemaining > 0f ? 1 : 0));
//                }

//                _ = SendFrameAsync(recipient, 0x81, body.ToArray());
//            }

//            // Log true CPU work time (excluding sleep/spin) every 20 ticks
//            // We can't tune it if we don't measure it! This is a simple telemetry log to monitor the performance of the tick processing. It helps identify if the server is keeping up with the desired tick rate and if any adjustments are needed.
//            double tickMs = (Stopwatch.GetTimestamp() - workStart) * 1000.0 / freq;
//            if (tickCount % 20 == 0)
//            {
//                LogTelemetry("TICK", $"tick={tickCount} players={active.Count} tick_ms={tickMs:F2}ms rejected={Interlocked.Read(ref rejectedInputs)}");
//            }

//            // Advance target by exact stepTicks to eliminate cumulative clock drift
//            nextTickTarget += stepTicks;

//            // Spiral-of-death guard: resync if a major stall put us >2 ticks behind
//            long afterWork = Stopwatch.GetTimestamp();
//            if (afterWork - nextTickTarget > stepTicks * 2)
//            {
//                LogTelemetry("WARN", $"Tick {tickCount} fell behind schedule; resyncing clock.");
//                nextTickTarget = afterWork + stepTicks;
//            }
//        }
//    }
//    catch (OperationCanceledException) { /* Expected on graceful shutdown */ }
//}, stoppingToken);