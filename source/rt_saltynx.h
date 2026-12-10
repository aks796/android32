/* rt_saltynx.h -- the FPS and resolution of the console overlays (Status
 * Monitor Overlay and its forks) for a port, through SaltyNX's shared page
 * (rt_saltynx.c). RT_SALTYNX 0 in port_config.h leaves it out. */
#ifndef RT_SALTYNX_H
#define RT_SALTYNX_H

/* At startup, once the services are up: connects to SaltyNX and finds or
 * makes the FPS block. Without SaltyNX it does nothing. */
void rt_saltynx_init(void);
/* Every presented frame (the EGL layer, after eglSwapBuffers): the overlay's
 * "alive" mark, the frame times, the frame rate once a second and the sizes:
 * the window the game draws, and the screen it is shown on (1280x720
 * handheld, 1920x1080 docked) when different. */
void rt_saltynx_present(void);

#endif /* RT_SALTYNX_H */
