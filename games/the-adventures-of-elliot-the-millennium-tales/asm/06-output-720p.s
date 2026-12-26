// Lower UE5's output target (GSystemResolution) from 1920x1080 to 1280x720.
// Shrinks the 14 live 1080p render targets and swapchain images to 720p
// (~75 MiB VRAM saved) and halves post-process/shading GPU load on Switch 1.
//! base = 0x200
//! option = output:1080 off Output target: 1080p (Original)
//! option = output:720 on Output target: 720p (Recommended, -75 MiB)
//! note = output:720 Render UI and scene composition at 1280x720 to save VRAM and boost FPS.
//! note = output:1080 Keep the game's original 1920x1080 output and UI resolution.
//! patch = @output:720 main+0x33f1fd0 0xfd400900 b:{packed_res_720} Packed GSystemResolution -> 1280x720
//! patch = @output:720 main+0x33f2078 0x294357b4 b:{parsed_res_720} Parsed r.SetRes -> 1280x720

packed_res_720:
    ldr d0, res_720_packed
    b main_33f1fd4

parsed_res_720:
    mov w21, #0x500
    mov w20, #0x2d0
    b main_33f207c

    .balign 8
res_720_packed:
    .word 0x00000500
    .word 0x000002d0
