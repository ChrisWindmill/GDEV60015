// External Dependencies SDL3, ASIO (standalone)
#include <SDL3/SDL.h>
#include <asio.hpp>

// Standard Library Dependencies
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

// Project Dependencies
#include "protocol.hpp"

using asio::ip::tcp;

// Helper function to encode a frame with a given opcode and body, returning the complete packet as a vector of bytes. The frame format includes a 2-byte length prefix, followed by the opcode and the body data.
struct RemoteEntity 
{
    uint16_t id = 0;
    float x = 400.0f;
    float y = 300.0f;
    int32_t hp = 100;
    int32_t score = 0;
    bool dashing = false;
};

// FrameDecoder class is responsible for decoding incoming byte streams into structured frames. It handles buffering, error checking, and frame extraction based on the protocol's specifications.
struct PendingInput 
{
    uint32_t seq;
    float dx;
    float dy;
    float dt;
    bool dashing;
};

// Draws a filled bar with a background and foreground color, representing a percentage value. The bar is drawn using SDL's rendering functions, and the colors are specified in RGB format.
void drawBar(SDL_Renderer* r, float x, float y, float w, float h, float pct, uint8_t cr, uint8_t cg, uint8_t cb) 
{
    pct = std::max(0.0f, std::min(1.0f, pct));
    SDL_SetRenderDrawColor(r, 40, 46, 60, 255);
    SDL_FRect bg{ x, y, w, h };
    SDL_RenderFillRect(r, &bg);
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_FRect fg{ x + 2, y + 2, (w - 4) * pct, h - 4 };
    SDL_RenderFillRect(r, &fg);
}

int main(int argc, char* argv[]) 
{
	// Parse command-line arguments for host, port, and character name, providing default values if not specified. This allows the client to connect to a specific server and identify itself with a chosen character name.
    std::string host = argc > 1 ? argv[1] : "127.0.0.1";
    std::string port = argc > 2 ? argv[2] : "7777";
    std::string charName = argc > 3 ? argv[3] : "Player1";

    asio::io_context io;
    tcp::socket sock(io);
    try {
        tcp::resolver res(io);
        asio::connect(sock, res.resolve(host, port));
        sock.non_blocking(true);
        sock.set_option(tcp::no_delay(true));
    }
    catch (const std::exception& e) {
        std::cerr << "Connection failed: " << e.what() << "\n";
        return 1;
    }

    // Step 1: Connect to the gateay server - Send OP_JOIN_REQ
	// The client sends a join request to the server, including the character name and an empty transfer ticket. 
    // This initiates the connection process and allows the server to register the new player.
    {
        Writer w;
        w.str(charName);
        w.str(""); // No transfer ticket in Week 2
        auto pkt = encodeFrame(OP_JOIN_REQ, w.bytes());
        asio::write(sock, asio::buffer(pkt));
    }

	// SDL failed... kill self with error code 1
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        return 1;
    }

	// Create an SDL window and renderer for the game client, setting the title to include the character name. The window dimensions are set to 800x620 pixels, providing a visual interface for the player.
    SDL_Window* window = SDL_CreateWindow(("GDEV60015 Week 2 - " + charName).c_str(), 800, 620, 0);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);

	// Game state variables for the client, including player ID, predicted and authoritative positions, dash cooldowns, round-trip time, cheat mode, and input tracking. These variables are used to manage the client's state and interactions with the server.
    uint16_t myId = 0;
	float predX = 400.0f, predY = 300.0f;   // Local predicted position
	float authX = 400.0f, authY = 300.0f;   // Server authoritative position
	float dashCooldown = 0.0f;              // Dash ability cooldown timer - example of client-side prediction and cooldown management for sample abilities. The client tracks the cooldown of the dash ability, allowing for responsive gameplay while ensuring that the server maintains authoritative control over game state.
	float dashRemaining = 0.0f;             // Dash ability active timer - example of client-side prediction and cooldown management for sample abilities. The client tracks the remaining duration of the dash ability, allowing for responsive gameplay while ensuring that the server maintains authoritative control over game state.
	float rttMs = 0.0f;                     // Round-trip time measurement for network latency, used to provide feedback to the player and adjust client-side prediction. The client measures the round-trip time of packets to estimate network latency, which can be displayed to the player and used to improve the responsiveness of the game.
    bool cheatSpeedHack = false;            // Cheat mode flag for speed hacking - example of a simple cheat implementation that can be toggled for testing purposes.
    bool reconciliationEnabled = true;      // Flag to enable or disable reconciliation - example of a feature flag that can be used to toggle the reconciliation logic.
    int rejectFlashFrames = 0;              // Counter for rejected flash frames - example of a simple frame rejection mechanism.

	// Networking and input tracking variables, including input sequence numbers, last acknowledged sequence, unacknowledged inputs, remote entities, and a frame decoder. 
	// These variables are used to manage the client's network communication and input state. Sequence numbers are important to ensure we can track which inputs have been acknowledged by the server, allowing for proper reconciliation and prediction of the player's state.
    uint32_t inputSeq = 0;
    uint32_t lastAckSeq = 0;
    std::deque<PendingInput> unacked;
    std::unordered_map<uint16_t, RemoteEntity> entities;
    FrameDecoder decoder;

    bool running = true;
    // This runs a local game loop as fast as it can - the local client and the server will get out of step.
	// the solid square (server), will often appear to be ahead/behind the hollow square (client) due to network latency and the fact that the server is authoritative.
    uint64_t lastTicks = SDL_GetTicks();
    uint64_t lastPingMs = lastTicks;

    while (running) 
    {

		// Fixed time steps (max 50ms) to avoid large jumps in case of a pause or debugger breakpoint. This ensures that the game loop runs at a consistent rate, preventing large jumps in game state and maintaining smooth gameplay.
        //constexpr float FIXED_DT = 0.05f; // Matches server's exact 20 Hz tick!
        //float simAccumulator = 0.0f;

        uint64_t now = SDL_GetTicks();
        float dt = std::min(0.05f, (now - lastTicks) / 1000.0f);
        lastTicks = now;

        if (dashCooldown > 0.0f)
        {
            dashCooldown = std::max(0.0f, dashCooldown - dt);
        }
        if (dashRemaining > 0.0f)
        {
            dashRemaining = std::max(0.0f, dashRemaining - dt);
        }
        if (rejectFlashFrames > 0)
        {
            rejectFlashFrames--;
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) running = false;
            if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
                // Support both C (Cheat) and H (Hack) so either intuitive key toggles speed-hack
				// Support R (Reconciliation) to toggle client-side reconciliation on/off
				// Consider the usability of your game and how players will interact with it when choosing key bindings for cheats and features. Providing multiple keys for the same action can improve accessibility and user experience.
                if (ev.key.key == SDLK_C || ev.key.key == SDLK_H) {
                    cheatSpeedHack = !cheatSpeedHack;
                    std::cout << "[CLIENT] Speed-hack cheat mode: " << (cheatSpeedHack ? "ON" : "OFF") << "\n";
                }
                else if (ev.key.key == SDLK_R) {
                    reconciliationEnabled = !reconciliationEnabled;
                    std::cout << "[CLIENT] Client reconciliation: " << (reconciliationEnabled ? "ON" : "OFF") << "\n";
                }
            }
        }

		// Gather input, evil ternary ifs make this cleaner, but feel free to expand into more verbose if/else statements if you prefer. The input gathering logic uses ternary operators to determine the direction of movement based on keyboard input, allowing for concise and readable code.
        const bool* keys = SDL_GetKeyboardState(nullptr);
        float dx = (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT] ? 1.0f : 0.0f)
            - (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT] ? 1.0f : 0.0f);
        float dy = (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN] ? 1.0f : 0.0f)
            - (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP] ? 1.0f : 0.0f);
        uint8_t dashPressed = keys[SDL_SCANCODE_SPACE] ? 1 : 0;

		// Normalize the input vector to ensure consistent movement speed in all directions. This prevents diagonal movement from being faster than horizontal or vertical movement, maintaining balanced gameplay mechanics.
		// note we use sqrtf here to avoid the more expensive std::hypotf call, since we don't need the precision of hypotf for this simple normalization.
        float len = std::sqrt(dx * dx + dy * dy);
        if (len > 1.0f) 
        { 
            dx /= len;
            dy /= len; 
        }

        if (cheatSpeedHack) {
            dx *= 4.0f; // Intentional illegal speed vector to trigger canonical server rejection
            dy *= 4.0f;
        }

        if (dashPressed && dashCooldown <= 0.0f) {
            dashCooldown = 2.0f;
            dashRemaining = 0.15f;
        }

		// Replace the sections maked with /*#0#*/ with the code in thoughts.cpp if you want to keep the client and server in perfect sync, but this is not required for Week 2. The client will be ahead of the server due to network latency and the fact that the server is authoritative. This is a common scenario in networked games, where the client predicts its own state to provide a responsive experience, while the server maintains the authoritative game state.
        // Local prediction step 
        /*#0#*/
        const float speed = (dashRemaining > 0.0f) ? 520.0f : 200.0f;
        predX = std::clamp(predX + dx * speed * dt, 24.0f, 776.0f);
        predY = std::clamp(predY + dy * speed * dt, 80.0f, 576.0f);

        // Send OP_INPUT_CMD every frame (even when idle, so server always sees dx=0, dy=0)
        /*#0#*/
        uint32_t seq = ++inputSeq;
        unacked.push_back({ seq, dx, dy, dt, dashRemaining > 0.0f });
        {
            Writer w;
            w.u32(seq);
            w.f32(dx);
            w.f32(dy);
            w.u8(dashPressed);
            auto pkt = encodeFrame(OP_INPUT_CMD, w.bytes());
            asio::error_code ec;
            asio::write(sock, asio::buffer(pkt), ec);
        }

        // Periodic Ping every 500ms so RTT gauge stays responsive
		// Tracking the RTT lets us improve the prediction and reconciliation logic, as we can adjust the client's state based on the measured network latency. This helps to provide a smoother gameplay experience for the player.
		// we could also use the heartbeats from the server to measure RTT, but this is a simple example of how to implement a client-side ping mechanism.
        if (now - lastPingMs >= 500) 
        {
            lastPingMs = now;
            Writer w;
            w.u32(static_cast<uint32_t>(now));
            auto pkt = encodeFrame(OP_PING, w.bytes());
            asio::error_code ec;
            asio::write(sock, asio::buffer(pkt), ec);
        }

        // Drain ALL queued packets from the non-blocking socket each frame
		// This ensures that the client processes all incoming data from the server, maintaining an up-to-date game state and allowing for responsive gameplay. The non-blocking socket allows the client to continue running its game loop without waiting for network operations to complete.
        uint8_t rxBuf[4096];
        while (true) 
        {
            asio::error_code ec;
            size_t n = sock.read_some(asio::buffer(rxBuf), ec);
            if (n == 0 || ec)
            {
                break;
            }

            decoder.feed(rxBuf, n);
            Frame f;
            while (decoder.next(f) == FrameDecoder::Status::Frame) 
            {
                Reader r(f.body);
                if (f.opcode == OP_WELCOME) 
                {
                    myId = r.u16();
                    std::string zone = r.str();
                    authX = predX = r.f32();
                    authY = predY = r.f32();
                    std::cout << "[WELCOME] EntityId=" << myId << " Zone=" << zone << "\n";
                }
                else if (f.opcode == OP_SNAPSHOT) 
                {
                    uint32_t srvTick = r.u32();
                    lastAckSeq = r.u32();
                    float hazR = r.f32();
                    uint8_t hazOn = r.u8();
                    uint16_t count = r.u16();
					(void)srvTick;  // mild warning suppression for unused variable, since we don't use the server tick in this example, but it could be used for more advanced prediction and reconciliation logic.
					(void)hazR;     // we really want to have /WX "Treat Warnings as Errors" on, but this is a simple example and we don't use the hazard radius in this example, so we just suppress the warning for now.
                    (void)hazOn;

					// Clear the previous entity list and repopulate it with the latest snapshot from the server. This ensures that the client has an up-to-date view of all remote entities in the game world, allowing for accurate rendering and interaction.
                    entities.clear();
                    for (uint16_t i = 0; i < count; ++i) 
                    {
                        RemoteEntity e;
                        e.id = r.u16();
                        e.x = r.f32();
                        e.y = r.f32();
                        e.hp = r.i32();
                        e.score = r.i32();
                        e.dashing = r.u8() != 0;
                        entities[e.id] = e;
                        if (e.id == myId) {
                            authX = e.x;
                            authY = e.y;
                        }
                    }

                    // Drop acknowledged inputs
                    while (!unacked.empty() && unacked.front().seq <= lastAckSeq)
                    {
                        unacked.pop_front();
                    }

                    // Canonical Server Reconciliation: reset to server state & replay unacked inputs
                    if (reconciliationEnabled) 
                    {
                        float rx = authX;
                        float ry = authY;
                        for (const auto& in : unacked) 
                        {
                            float s = in.dashing ? 520.0f : 200.0f;
							// /*##*/ Change these to FIXED_DT if you want to keep the client and server in perfect sync, but this is not required for Week 2. The client will be ahead of the server due to network latency and the fact that the server is authoritative. This is a common scenario in networked games, where the client predicts its own state to provide a responsive experience, while the server maintains the authoritative game state.
                            rx = std::clamp(rx + in.dx * s * in.dt, 24.0f, 776.0f);
                            ry = std::clamp(ry + in.dy * s * in.dt, 80.0f, 576.0f);
                        }
                        predX = rx;
                        predY = ry;
                    }
                }
                else if (f.opcode == OP_PONG) 
                {
                    uint32_t sentMs = r.u32();
                    rttMs = float(SDL_GetTicks() - sentMs);
                }
                else if (f.opcode == OP_REJECTED) 
                {
                    rejectFlashFrames = 15;
                    unacked.clear();
                    predX = authX;
                    predY = authY;
                    std::cout << "[SERVER REJECTED] " << r.str() << "\n";
                }
            }
        }

		// Rendering of the UI - largely decorative but useful to remind you about SDL_RenderDebugText() and SDL_RenderDrawRect()/SDL_RenderFillRect() for Week 2. The rendering code uses SDL's rendering functions to draw the game state, including the player's position, remote entities, and HUD elements. This provides visual feedback to the player and helps to illustrate the effects of client-side prediction and server reconciliation.
        // Render Background & HUD Panel
        SDL_SetRenderDrawColor(renderer, 18, 22, 29, 255);
        SDL_RenderClear(renderer);

        // Top HUD Strip
        SDL_SetRenderDrawColor(renderer, rejectFlashFrames > 0 ? 120 : 28, 33, 44, 255);
        SDL_FRect hud{ 0, 0, 800, 68 };
        SDL_RenderFillRect(renderer, &hud);

        float predErr = std::hypot(predX - authX, predY - authY);
        float dashReadyPct = 1.0f - (dashCooldown / 2.0f);

        drawBar(renderer, 16, 12, 180, 16, dashReadyPct, 88, 166, 255);
        drawBar(renderer, 220, 12, 180, 16, std::min(1.0f, predErr / 50.0f), 243, 156, 18);
        drawBar(renderer, 424, 12, 180, 16, std::min(1.0f, rttMs / 250.0f), 46, 204, 113);

        // Crisp Built-in SDL3 Debug Labels Under Each Bar
        char lblDash[48], lblErr[48], lblRtt[48], lblStatus[64];
        std::snprintf(lblDash, sizeof(lblDash), "DASH READY: %3.0f%%", dashReadyPct * 100.0f);
        std::snprintf(lblErr, sizeof(lblErr), "PRED ERROR: %4.1f px", predErr);
        std::snprintf(lblRtt, sizeof(lblRtt), "NET RTT:    %4.0f ms", rttMs);
        std::snprintf(lblStatus, sizeof(lblStatus), "CHEAT:%s  RECON:%s",
            cheatSpeedHack ? "ON " : "OFF",
            reconciliationEnabled ? "ON" : "OFF");

        SDL_SetRenderDrawColor(renderer, 210, 220, 235, 255);
        SDL_RenderDebugText(renderer, 16, 34, lblDash);
        SDL_RenderDebugText(renderer, 220, 34, lblErr);
        SDL_RenderDebugText(renderer, 424, 34, lblRtt);

        SDL_SetRenderDrawColor(renderer, cheatSpeedHack ? 255 : 160, cheatSpeedHack ? 100 : 180, 100, 255);
        SDL_RenderDebugText(renderer, 624, 16, lblStatus);

        // Arena Bounds
        SDL_SetRenderDrawColor(renderer, 52, 62, 82, 255);
        SDL_FRect arena{ 24, 80, 752, 496 };
        SDL_RenderRect(renderer, &arena);

        // Remote Players (Amber Filled)
        for (const auto& [id, ent] : entities) 
        {
            if (id == myId)
            {
                continue;
            }

            SDL_SetRenderDrawColor(renderer, 243, 156, 18, 255);
            SDL_FRect rRect{ ent.x - 12, ent.y - 12, 24, 24 };
            SDL_RenderFillRect(renderer, &rRect);
        }

        // Canonical Server Position (Solid Green)
        SDL_SetRenderDrawColor(renderer, 46, 204, 113, 255);
        SDL_FRect authRect{ authX - 13, authY - 13, 26, 26 };
        SDL_RenderFillRect(renderer, &authRect);

        // Local Predicted Position (Cyan Outline)
        SDL_SetRenderDrawColor(renderer, 88, 166, 255, 255);
        SDL_FRect predRect{ predX - 15, predY - 15, 30, 30 };
        SDL_RenderRect(renderer, &predRect);

        // Bottom Legend Strip (Controls + Visual Key)
        SDL_SetRenderDrawColor(renderer, 24, 28, 38, 255);
        SDL_FRect footer{ 0, 584, 800, 36 };
        SDL_RenderFillRect(renderer, &footer);

        // Mini legend swatches
        SDL_SetRenderDrawColor(renderer, 46, 204, 113, 255);
        SDL_FRect swAuth{ 16, 596, 12, 12 };
        SDL_RenderFillRect(renderer, &swAuth);

        SDL_SetRenderDrawColor(renderer, 88, 166, 255, 255);
        SDL_FRect swPred{ 148, 596, 12, 12 };
        SDL_RenderRect(renderer, &swPred);

        SDL_SetRenderDrawColor(renderer, 200, 210, 225, 255);
        SDL_RenderDebugText(renderer, 32,  598, "Server Auth");
        SDL_RenderDebugText(renderer, 154, 598, "Client Pred");
        SDL_RenderDebugText(renderer, 262, 598, "| [WASD/Arrows] Move [Space] Dash [C/H] Cheat [R] Recon");

        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return 0;
}