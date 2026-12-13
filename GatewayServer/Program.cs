using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Net;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Text;

// #define LOG_TO_DISK

// Builds a minimal web application for the GatewayServer, which handles player sessions, game ticks, and telemetry.
// WebApplication is used to expose HTTP endpoints for telemetry and control commands, while a TCP listener manages player connections and game state updates.
var builder = WebApplication.CreateBuilder(args);
builder.Logging.SetMinimumLevel(LogLevel.Warning);
var app = builder.Build();
var stoppingToken = app.Lifetime.ApplicationStopping;

// Parse command-line arguments for configuration, including admin port, game TCP port, node ID, service name, and gateway URL. Defaults are provided if arguments are missing or invalid.
int adminPort = args.Length > 0 && int.TryParse(args[0], out var ap) ? ap : 5011;
int gameTcpPort = args.Length > 1 && int.TryParse(args[1], out var gp) ? gp : 7777;
string nodeId = args.Length > 2 ? args[2] : $"world-{adminPort}";
string serviceName = args.Length > 3 ? args[3] : $"World Shard ({adminPort})";
string gatewayUrl = args.Length > 4 ? args[4] : "http://127.0.0.1:5000";

var uptime = Stopwatch.StartNew();
var sessions = new ConcurrentDictionary<ushort, PlayerSession>();
var telemetryLock = new object();
var telemetryLines = new LinkedList<(long Seq, string Line)>();
long telemetrySeq = 1;

// Logs telemetry messages with a timestamp and category, maintaining a maximum of 500 recent entries. Thread-safe access is ensured using a lock.
void LogTelemetry(string cat, string msg)
{
    string line = $"[{DateTime.UtcNow:HH:mm:ss.fff}] [{cat}] {msg}";
    #if LOG_TO_DISK
    Console.WriteLine(line); 
    File.AppendAllText($"telemetry-{nodeId}.log", line + Environment.NewLine);
    #endif
    lock (telemetryLock)
    {
        telemetryLines.AddLast((telemetrySeq++, line));
        while (telemetryLines.Count > 500) telemetryLines.RemoveFirst();
    }
}

ushort nextEntityId = 1;
long tickCount = 0;
long rejectedInputs = 0;
int addedLatencyMs = 0;
int jitterMs = 0;
bool heartbeatKilled = false;

LogTelemetry("BOOT", $"{serviceName} starting (Admin=:{adminPort}, GameTCP=:{gameTcpPort})");

// TCP based game listener
// _ = is discard in C#, used here to indicate that the returned Task is intentionally not awaited, allowing the listener to run in the background without blocking the main thread.
// The listener accepts incoming TCP connections, assigns a unique entity ID to each player, and starts handling their session asynchronously.
// uses lambda expressions and async/await for non-blocking I/O operations, ensuring scalability and responsiveness in handling multiple player connections concurrently.
// consider the limitations of using a TcpListener in a production environment, such as connection limits, error handling, and security concerns (e.g., encryption, authentication).
_ = Task.Run(async () =>
{
    var listener = new TcpListener(IPAddress.Any, gameTcpPort);
    listener.Start();
    try
    {
        while (!stoppingToken.IsCancellationRequested)
        {
            var tcpClient = await listener.AcceptTcpClientAsync();
            tcpClient.NoDelay = true;
            ushort id = nextEntityId++;
            var session = new PlayerSession(id, tcpClient);
            sessions[id] = session;
            _ = HandleClientAsync(session, stoppingToken); // again, discard the returned Task to run in the background, stopping when the application is shutting down.
        }
    }
    catch (Exception ex) 
    { 
        LogTelemetry("ERROR", ex.Message); 
    }
}, stoppingToken);

// Handles the lifecycle of a player's session, reading incoming data, processing frames based on opcodes, and managing disconnections.
async Task HandleClientAsync(PlayerSession session, CancellationToken stoppingToken)
{
    var stream = session.Client.GetStream();
    var rxBuffer = new List<byte>();    
    var temp = new byte[1024];

    try
    {
        while (!stoppingToken.IsCancellationRequested && session.Client.Connected)
        {
            int read = await stream.ReadAsync(temp);
            // No data read indicates the client has disconnected, so we break the loop to clean up the session.
            if (read == 0)
            {
                break;
            }

            // Append the newly read bytes to the rxBuffer for processing. This allows us to handle cases where a complete frame may not be received in a single read operation.
            for (int i = 0; i < read; i++)
            {
                rxBuffer.Add(temp[i]);
            }

            // Process all complete frames in the rxBuffer. Each frame starts with a 2-byte length prefix, followed by an opcode and payload.
            while (rxBuffer.Count >= 2)
            {
                ushort frameLen = (ushort)(rxBuffer[0] | (rxBuffer[1] << 8));
                // Validate the frame length to ensure it is within acceptable bounds. A frame length of 0 or greater than 4096 bytes is considered invalid and will throw an exception.
                if (frameLen == 0 || frameLen > 4096)
                {
                    throw new InvalidOperationException("Invalid frame length");
                }
                // Check if we have received enough bytes for the complete frame. If not, we break out of the loop and wait for more data to arrive.
                if (rxBuffer.Count < 2 + frameLen)
                {
                    break;
                }

                // Extract the opcode and payload from the received frame. The opcode is a single byte that indicates the type of operation, and the payload contains the associated data.
                byte opcode = rxBuffer[2];
                byte[] payload = rxBuffer.Skip(3).Take(frameLen - 1).ToArray();
                rxBuffer.RemoveRange(0, 2 + frameLen);

                // Process the extracted frame asynchronously, allowing the server to handle multiple frames and clients concurrently without blocking the main thread.
                await ProcessClientFrameAsync(session, opcode, payload);
            }
        }
    }
    catch (Exception ex)
    {
        LogTelemetry("DISCONNECT", $"Entity {session.EntityId} ({session.Name}) disconnected: {ex.Message}");
    }
    finally
    {
        // Clean up the session by removing it from the sessions dictionary and disposing of the TcpClient to free up resources.
        sessions.TryRemove(session.EntityId, out _);
        session.Client.Dispose();
    }
}

// Processes a single frame from a client, handling different opcodes such as join requests, input commands, and ping messages. Each opcode triggers specific logic to update the player's state or respond to the client.
async Task ProcessClientFrameAsync(PlayerSession s, byte opcode, byte[] payload)
{
    if (opcode == 0x01) // OP_JOIN_REQ
    {
        // Read the player's name from the payload, which is prefixed with a 2-byte length. This allows for variable-length names to be processed correctly.
        int nameLen = BinaryPrimitives.ReadUInt16LittleEndian(payload.AsSpan(0, 2));
        s.Name = Encoding.UTF8.GetString(payload, 2, nameLen);
        LogTelemetry("JOIN", $"Player '{s.Name}' joined as Entity {s.EntityId}");

        var welcome = new List<byte>();
        WriteU16(welcome, s.EntityId);
        WriteStr(welcome, "overworld-1");
        WriteF32(welcome, s.X);
        WriteF32(welcome, s.Y);
        WriteI32(welcome, s.Hp);
        WriteI32(welcome, s.Score);
        WriteU32(welcome, 1);
        await SendFrameAsync(s, 0x80, welcome.ToArray());
    }
    else if (opcode == 0x02) // OP_INPUT_CMD
    {
        // Read the input command from the payload, which includes a sequence number, movement vector (dx, dy), and a dash flag. This allows the server to process player inputs in a consistent manner.
        uint seq = BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(0, 4));   // sequence number for input command - used for client-side prediction and server reconciliation
        float dx = BinaryPrimitives.ReadSingleLittleEndian(payload.AsSpan(4, 4));
        float dy = BinaryPrimitives.ReadSingleLittleEndian(payload.AsSpan(8, 4));
        bool dash = payload[12] != 0;

        // Canonical Validation: reject NaN/Inf or speed-hack vectors > 1.05 (fliating point inaccuracy)
        float magSq = dx * dx + dy * dy;
        if (!float.IsFinite(dx) || !float.IsFinite(dy) || magSq > 1.05f)
        {
            Interlocked.Increment(ref rejectedInputs);
            LogTelemetry("REJECT", $"Rejected illegal move from {s.Name} (dx={dx:F2}, dy={dy:F2})");
            var rej = new List<byte>();
            WriteStr(rej, "Illegal movement magnitude");
            await SendFrameAsync(s, 0x84, rej.ToArray());
            return;
        }

        s.LastAckSeq = seq;
        s.InputDx = dx;
        s.InputDy = dy;

        // Handle dash input with cooldown logic. If the player attempts to dash while on cooldown, the input is rejected and logged. Otherwise, the dash is activated, and the cooldown timer is reset.
        // Gives an example of how to implement a simple ability system with cooldowns in a multiplayer game server, ensuring fair play and preventing abuse of abilities.
        if (dash)
        {
            if (s.DashCooldown <= 0f)
            {
                s.DashCooldown = 2.0f;
                s.DashRemaining = 0.15f;
                LogTelemetry("ABILITY", $"{s.Name} activated Dash");
            }
            else
            {
                Interlocked.Increment(ref rejectedInputs);
                LogTelemetry("REJECT", $"{s.Name} Dash rejected (cooldown {s.DashCooldown:F2}s remaining)");
            }
        }
    }
    else if (opcode == 0x03) // OP_PING
    {
        // Respond to ping requests with a pong message, echoing back the received payload. This allows clients to measure round-trip latency and maintain connection health.
        await SendFrameAsync(s, 0x82, payload);
    }
}

// Canonical 20 Hz Simulation Tick
_ = Task.Run(async () =>
{
    var clock = Stopwatch.StartNew();
    const float dt = 0.05f;

    while (true)
    {
        long t0 = clock.ElapsedMilliseconds;
        tickCount++;

        // Update player positions based on their input and dash state, applying movement constraints to keep players within the game boundaries. The speed is adjusted based on whether the player is dashing or moving normally.
        foreach (var s in sessions.Values)
        {
            if (s.DashCooldown > 0f) s.DashCooldown = MathF.Max(0f, s.DashCooldown - dt);
            float speed = 200f;
            if (s.DashRemaining > 0f)
            {
                s.DashRemaining = MathF.Max(0f, s.DashRemaining - dt);
                speed = 520f;
            }

            s.X = Math.Clamp(s.X + s.InputDx * speed * dt, 24f, 776f);
            s.Y = Math.Clamp(s.Y + s.InputDy * speed * dt, 80f, 576f);
        }

        // Broadcast OP_SNAPSHOT (0x81) to all sessions
        var active = sessions.Values.ToList();
        foreach (var recipient in active)
        {
            // Construct the snapshot message body, including the current tick count, last acknowledged sequence number, hazard information, and the state of all active players.
            var body = new List<byte>();
            WriteU32(body, (uint)tickCount);
            WriteU32(body, recipient.LastAckSeq);
            WriteF32(body, 0f); // hazardRadius (used in Week 3)
            body.Add(0);        // hazardActive
            WriteU16(body, (ushort)active.Count);

            // For each active player, write their entity ID, position, health, score, and dash state to the snapshot message. This allows clients to receive a consistent view of the game state for all players.
            foreach (var ent in active)
            {
                WriteU16(body, ent.EntityId);
                WriteF32(body, ent.X);
                WriteF32(body, ent.Y);
                WriteI32(body, ent.Hp);
                WriteI32(body, ent.Score);
                body.Add((byte)(ent.DashRemaining > 0f ? 1 : 0));
            }

            _ = SendFrameAsync(recipient, 0x81, body.ToArray());
        }

        // Log telemetry every 20 ticks, including the number of active players, tick processing time, and the count of rejected inputs. This provides insight into server performance and player activity.
        double tickMs = (clock.ElapsedTicks - (t0 * Stopwatch.Frequency / 1000.0)) * 1000.0 / Stopwatch.Frequency;
        if (tickCount % 20 == 0)
        {
            LogTelemetry("TICK", $"tick={tickCount} players={active.Count} tick_ms={tickMs:F2}ms rejected={Interlocked.Read(ref rejectedInputs)}");
        }

        // Sleep to maintain a consistent tick rate of 20 Hz, adjusting for the time taken to process the current tick. This ensures that the server maintains a steady update rate for all connected clients.
        // Note - this sleep is not precise, and the actual tick rate may vary slightly due to system scheduling and processing time. In a production environment, consider using a more robust timing mechanism or game loop framework to achieve more accurate tick rates.
        // the default windows timer resolution is 15.6ms, so the actual tick rate may vary slightly due to system scheduling and processing time. In a production environment, consider using a more robust timing mechanism or game loop framework to achieve more accurate tick rates.
        int sleepMs = Math.Max(1, 50 - (int)(clock.ElapsedMilliseconds - t0));
        await Task.Delay(sleepMs);
    }
});

// Gateway Heartbeat Loop
_ = Task.Run(async () =>
{
    using var http = new HttpClient { Timeout = TimeSpan.FromMilliseconds(800) };
    while (true)
    {
        await Task.Delay(1000);
        if (heartbeatKilled)
        {
            continue;
        }
        try
        {
            await http.PostAsJsonAsync($"{gatewayUrl.TrimEnd('/')}/api/cluster/heartbeat", new
            {
                NodeId = nodeId,
                ServiceName = serviceName,
                IpAddress = "127.0.0.1",
                Port = adminPort,
                Role = "WorldServer",
                Health = addedLatencyMs > 200 ? "Degraded" : "Healthy",
                PlayerCount = sessions.Count,
                MaxPlayers = 100,
                UptimeSeconds = uptime.Elapsed.TotalSeconds
            });
        }
        catch 
        {
            // Error is ignored to prevent heartbeat failures from crashing the server. In a production environment, consider logging these errors for monitoring and alerting purposes.
        }
    }
}, stoppingToken);


// ClusterMonitor Telemetry & Chaos Endpoints
// The following endpoints provide telemetry data and allow for administrative control of the server, including simulating network conditions and shutting down the server gracefully.
// This is useful for testing and monitoring the server's behavior under different conditions, as well as for gathering performance metrics and debugging issues in a controlled environment.
app.MapPost("/api/telemetry/register", () => Results.Ok());
app.MapGet("/api/telemetry/feed", (long after) =>
{
    lock (telemetryLock)
    {
        long latest = telemetrySeq - 1;
        var lines = telemetryLines.Where(x => x.Seq > after).Select(x => x.Line).ToList();
        return Results.Ok(new { Sequence = latest, Lines = lines });
    }
});

app.MapPost("/api/admin/control", (ControlCmd cmd, IHostApplicationLifetime life) =>
{
    LogTelemetry("CHAOS", $"Command={cmd.Command} Latency={cmd.AddedLatencyMs}ms Jitter={cmd.JitterMs}ms");
    if (cmd.Command == "SHUTDOWN") _ = Task.Run(async () => { await Task.Delay(150); life.StopApplication(); });
    if (cmd.Command == "KILL_HEARTBEAT") heartbeatKilled = true;
    if (cmd.Command == "RESUME_HEARTBEAT") heartbeatKilled = false;
    if (cmd.Command == "SET_NETEM") { addedLatencyMs = cmd.AddedLatencyMs; jitterMs = cmd.JitterMs; }
    return Results.Ok();
});

app.Run($"http://0.0.0.0:{adminPort}");

async Task SendFrameAsync(PlayerSession s, byte opcode, byte[] body)
{
    // Simulate network latency and jitter if configured. This allows for testing how the server and clients handle varying network conditions, which is important for ensuring a smooth gameplay experience under real-world conditions.
    if (addedLatencyMs > 0)
    {
        int jit = jitterMs > 0 ? Random.Shared.Next(-jitterMs, jitterMs + 1) : 0;
        await Task.Delay(Math.Max(0, addedLatencyMs + jit));
    }

    // Construct the packet with a 2-byte length prefix, followed by the opcode and payload. This format allows clients to easily parse incoming frames and handle them appropriately based on the opcode.
    ushort len = (ushort)(1 + body.Length);
    byte[] pkt = new byte[2 + len];
    pkt[0] = (byte)(len & 0xFF);
    pkt[1] = (byte)((len >> 8) & 0xFF);
    pkt[2] = opcode;
    Buffer.BlockCopy(body, 0, pkt, 3, body.Length);
    try 
    { 
        await s.Client.GetStream().WriteAsync(pkt); 
    } 
    catch 
    {
        // Ignore write errors, as the client may have disconnected. In a production environment, consider logging these errors for monitoring and debugging purposes.
    }
}

// Helper methods for writing various data types to a byte list in little-endian format, which is commonly used in network protocols for consistent data representation across different platforms.
// Windows is little-endian, so this is a natural choice for the server. These methods simplify the process of constructing network packets by handling the byte-level representation of different data types.
static void WriteU16(List<byte> b, ushort v) { b.Add((byte)(v & 0xFF)); b.Add((byte)((v >> 8) & 0xFF)); }
static void WriteU32(List<byte> b, uint v) { for (int i = 0; i < 4; i++) b.Add((byte)((v >> (8 * i)) & 0xFF)); }
static void WriteI32(List<byte> b, int v) => WriteU32(b, (uint)v);
static void WriteF32(List<byte> b, float v) { Span<byte> tmp = stackalloc byte[4]; BinaryPrimitives.WriteSingleLittleEndian(tmp, v); b.AddRange(tmp.ToArray()); }
static void WriteStr(List<byte> b, string s) { var bytes = Encoding.UTF8.GetBytes(s); WriteU16(b, (ushort)bytes.Length); b.AddRange(bytes); }

// Control command structure for administrative actions, including shutting down the server, killing or resuming the heartbeat, and setting network emulation parameters such as added latency and jitter. This allows for flexible control of the server's behavior during testing and operation.
record ControlCmd(string Command, int AddedLatencyMs = 0, int JitterMs = 0);

// Represents a player session, encapsulating the player's state, connection, and game-related properties. This class is used to manage individual players in the game, including their position, health, score, and input state.
sealed class PlayerSession(ushort entityId, TcpClient client)
{
    public ushort EntityId { get; } = entityId;
    public TcpClient Client { get; } = client;
    public string Name { get; set; } = $"Player{entityId}";
    public float X { get; set; } = 400f;
    public float Y { get; set; } = 300f;
    public int Hp { get; set; } = 100;
    public int Score { get; set; } = 0;
    public float InputDx { get; set; }
    public float InputDy { get; set; }
    public float DashCooldown { get; set; }
    public float DashRemaining { get; set; }
    public uint LastAckSeq { get; set; }
}