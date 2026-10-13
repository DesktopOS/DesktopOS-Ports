// The engine's window, input, Vulkan, clipboard and sound hooks for DesktopOS, in place of
// upstream's SDL and X11 ones (code/sdl, code/unix/linux_*.c), which they follow. The window and the
// sound stream are served by window.cpp and sound.cpp through desktop.h. Upstream's unix_main.c and
// unix_shared.c supply main and the rest of the system layer.

#include "client/client.h"
#include "client/snd_local.h"
#include "desktop.h"

#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan_desktop.h>

// Quake3e names the window after the game.
static char window_title[] = CLIENT_WINDOW_TITLE;

static void *vulkan_library;
static PFN_vkGetInstanceProcAddr get_instance_proc_addr;

static cvar_t *in_mouse;
static cvar_t *in_nograb;
static cvar_t *cl_consoleKeys;

// The window size the renderer was last started with, and when the window last changed size.
static int renderer_width, renderer_height;
static int resized_at;

// After a change of size, the renderer is restarted for the new one once the window has kept it
// this long, so dragging a divider restarts it once rather than for every step.
#define RESIZE_SETTLE_MSEC 300

// As many console keys as upstream's SDL input reads.
#define MAX_CONSOLE_KEYS 16

// Whether a key or a typed character opens the console, by cl_consoleKeys: key names or character
// codes. Upstream's SDL input reads it the same way (code/sdl/sdl_input.c, IN_IsConsoleKey).
static qboolean is_console_key( int key, int character )
{
	typedef struct {
		qboolean is_character;
		int value;
	} console_key_t;

	static console_key_t console_keys[ MAX_CONSOLE_KEYS ];
	static int count;
	int i;

	if ( cl_consoleKeys->modified )
	{
		const char *text = cl_consoleKeys->string;
		const char *token;

		cl_consoleKeys->modified = qfalse;
		count = 0;
		while ( count < MAX_CONSOLE_KEYS )
		{
			int code;

			token = COM_Parse( &text );
			if ( !token[0] )
				break;

			code = Com_HexStrToInt( token );
			if ( code > 0 )
			{
				console_keys[ count ].is_character = qtrue;
				console_keys[ count ].value = code;
			}
			else
			{
				console_keys[ count ].is_character = qfalse;
				console_keys[ count ].value = Key_StringToKeynum( token );
				if ( console_keys[ count ].value <= 0 )
					continue;
			}
			count++;
		}
	}

	// A key that is its own character is judged as the character.
	if ( key == character )
		key = 0;

	for ( i = 0; i < count; i++ )
	{
		if ( console_keys[ i ].is_character ? character && console_keys[ i ].value == character
		                                     : key && console_keys[ i ].value == key )
			return qtrue;
	}
	return qfalse;
}


/*
===============
VKimp_Init

Opens the window on first use, and keeps it through renderer restarts: closing and opening a tiled
window would rearrange the screen. The renderer draws at the window's size.
===============
*/
void VKimp_Init( glconfig_t *config )
{
	int width, height;

	Com_DPrintf( "VKimp_Init()\n" );

	if ( !vulkan_library )
	{
		vulkan_library = Sys_LoadLibrary( "libvulkan.so.1" );
		if ( vulkan_library )
			get_instance_proc_addr = (PFN_vkGetInstanceProcAddr) Sys_LoadFunction( vulkan_library, "vkGetInstanceProcAddr" );
		if ( !get_instance_proc_addr )
			Com_Error( ERR_FATAL, "VKimp_Init: could not load the Vulkan loader, libvulkan.so.1" );
	}

	if ( desktop_window_open( cl_title[0] ? cl_title : window_title, r_fullscreen->integer ) != 0 )
		Com_Error( ERR_FATAL, "VKimp_Init: could not open a window" );

	desktop_window_size( &width, &height );
	renderer_width = width;
	renderer_height = height;
	resized_at = 0;

	config->vidWidth = width;
	config->vidHeight = height;
	config->windowAspect = (float) width / (float) height;
	config->colorBits = 24;
	config->depthBits = 24;
	config->stencilBits = 8;
	config->isFullscreen = qfalse;
	config->stereoEnabled = qfalse;
	config->displayFrequency = 60;
	config->driverType = GLDRV_ICD;
	config->hardwareType = GLHW_GENERIC;

	Com_Printf( "Window of %ix%i pixels.\n", width, height );

	in_mouse = Cvar_Get( "in_mouse", "1", CVAR_ARCHIVE );
	Cvar_CheckRange( in_mouse, "0", "1", CV_INTEGER );
	Cvar_SetDescription( in_mouse, "Mouse input: 0 ignores the mouse, 1 captures it for relative motion." );
	in_nograb = Cvar_Get( "in_nograb", "0", CVAR_ARCHIVE );
	Cvar_SetDescription( in_nograb, "Do not capture mouse in game, may be useful during online streaming." );
	// ~ and `, as keys and characters
	cl_consoleKeys = Cvar_Get( "cl_consoleKeys", "~ ` 0x7e 0x60", CVAR_ARCHIVE );
	Cvar_SetDescription( cl_consoleKeys, "Space delimited list of key names or characters that toggle the console." );

	HandleEvents();
	Key_ClearStates();
}


/*
===============
VKimp_Shutdown

The window stays for the next VKimp_Init, and the process's end closes it; the pointer is released
meanwhile.
===============
*/
void VKimp_Shutdown( qboolean unloadDLL )
{
	desktop_window_capture( 0 );
}


void *VK_GetInstanceProcAddr( VkInstance instance, const char *name )
{
	return (void *) get_instance_proc_addr( instance, name );
}


/*
===============
VK_CreateSurface

A surface for the window, through VK_DESKTOP_window_surface, which the renderer enables with every
instance extension named *_surface. Where the compositor does not compose on the GPU, the surface is
made but no device presents to it, and the renderer fails to find one.
===============
*/
qboolean VK_CreateSurface( VkInstance instance, VkSurfaceKHR *surface )
{
	VkWindowSurfaceCreateInfoDESKTOP info;
	PFN_vkCreateWindowSurfaceDESKTOP create;

	create = (PFN_vkCreateWindowSurfaceDESKTOP) get_instance_proc_addr( instance, "vkCreateWindowSurfaceDESKTOP" );
	if ( !create )
	{
		Com_Printf( S_COLOR_YELLOW "Vulkan has no VK_DESKTOP_window_surface\n" );
		return qfalse;
	}

	Com_Memset( &info, 0, sizeof( info ) );
	info.sType = VK_STRUCTURE_TYPE_WINDOW_SURFACE_CREATE_INFO_DESKTOP;
	info.window = desktop_window_surface();
	return create( instance, &info, NULL, surface ) == VK_SUCCESS ? qtrue : qfalse;
}


/*
===============
GLimp_InitGamma

There is no hardware gamma ramp. The renderer applies r_gamma itself: in a post-processing pass with
r_fbo 1, and otherwise to textures as it loads them.
===============
*/
void GLimp_InitGamma( glconfig_t *config )
{
	config->deviceSupportsGamma = qfalse;
}


void GLimp_SetGamma( unsigned char red[256], unsigned char green[256], unsigned char blue[256] )
{
}


/*
===============
HandleEvents

Queues what the window received since the last frame.
===============
*/
void HandleEvents( void )
{
	static int last_key_down;
	desktop_input events[ 64 ];
	int count, i, time;

	time = Sys_Milliseconds();
	while ( ( count = desktop_window_input( events, ARRAY_LEN( events ) ) ) > 0 )
	{
		for ( i = 0; i < count; i++ )
		{
			const desktop_input *event = &events[ i ];

			switch ( event->kind )
			{
			case DESKTOP_INPUT_KEY:
				{
					int key = event->key;

					// Held keys repeat for the console and menus, not in play.
					if ( event->repeat && Key_GetCatcher() == 0 )
						break;
					if ( key == '`' || is_console_key( key, 0 ) )
						key = K_CONSOLE;
					Sys_QueEvent( time, SE_KEY, key, event->down ? qtrue : qfalse, 0, NULL );
					if ( event->down )
						last_key_down = key;
					else
						last_key_down = 0;
				}
				break;

			case DESKTOP_INPUT_CHARACTER:
				// The console key types nothing.
				if ( last_key_down == K_CONSOLE )
					break;
				if ( event->repeat && Key_GetCatcher() == 0 )
					break;
				if ( event->character >= ' ' && is_console_key( 0, event->character ) )
				{
					Sys_QueEvent( time, SE_KEY, K_CONSOLE, qtrue, 0, NULL );
					Sys_QueEvent( time, SE_KEY, K_CONSOLE, qfalse, 0, NULL );
				}
				else
					Sys_QueEvent( time, SE_CHAR, event->character, 0, 0, NULL );
				break;

			case DESKTOP_INPUT_MOTION:
				Sys_QueEvent( time, SE_MOUSE, event->dx, event->dy, 0, NULL );
				break;

			case DESKTOP_INPUT_FOCUS:
				last_key_down = 0;
				Key_ClearStates();
				gw_active = event->down ? qtrue : qfalse;
				break;

			case DESKTOP_INPUT_RESIZE:
				resized_at = time ? time : 1;
				break;

			case DESKTOP_INPUT_CLOSE:
				Cbuf_ExecuteText( EXEC_APPEND, "quit Closed window\n" );
				break;

			case DESKTOP_INPUT_PASTE:
				// Control+V, which the console's fields take as paste.
				Sys_QueEvent( time, SE_CHAR, 'v' - 'a' + 1, 0, 0, NULL );
				break;
			}
		}
	}
}


/*
===============
IN_Frame

Asks for the pointer while the game wants mouse input: focused, with the console closed. Restarts
the renderer once a changed window size has settled.
===============
*/
void IN_Frame( void )
{
	qboolean wanted;

	if ( !in_mouse )
		return;

	wanted = gw_active && in_mouse->integer && !in_nograb->integer &&
		!( Key_GetCatcher() & KEYCATCH_CONSOLE );
	desktop_window_capture( wanted );

	if ( resized_at && Sys_Milliseconds() - resized_at >= RESIZE_SETTLE_MSEC )
	{
		int width, height;

		desktop_window_size( &width, &height );
		if ( width == renderer_width && height == renderer_height )
		{
			resized_at = 0;
		}
		else if ( !( cls.state > CA_DISCONNECTED && cls.state < CA_ACTIVE ) )
		{
			// Not while connecting or loading, which a restart would interrupt; VKimp_Init clears
			// it once the renderer has the new size.
			Cbuf_AddText( "vid_restart\n" );
			resized_at = Sys_Milliseconds();
		}
	}
}


qboolean Key_CapsLockOn( void )
{
	return desktop_window_caps_lock() ? qtrue : qfalse;
}


/*
===============
Sys_GetClipboardData

The clipboard's text up to its first line break, from Z_Malloc, as upstream's SDL version gives it.
===============
*/
char *Sys_GetClipboardData( void )
{
	char *text = desktop_window_clipboard();
	char *data = NULL;

	if ( text )
	{
		if ( text[0] != '\0' )
		{
			size_t size = strlen( text ) + 1;
			data = Z_Malloc( size );
			Q_strncpyz( data, text, size );
			strtok( data, "\n\r\b" );
		}
		free( text );
	}
	return data;
}


// The clipboard holds text only.
void Sys_SetClipboardBitmap( const byte *bitmap, int length )
{
}


/*
===============
SNDDMA_Init

One stereo stream of signed 16-bit samples at the rate s_khz names, through the Audio service.
===============
*/
extern cvar_t *s_khz;

static int16_t *sound_buffer;

qboolean SNDDMA_Init( void )
{
	int rate, samples;

	switch ( s_khz->integer )
	{
	case 8:  rate = 8000; break;
	case 11: rate = 11025; break;
	case 44: rate = 44100; break;
	case 48: rate = 48000; break;
	default: rate = 22050; break;
	}

	// The ring the engine mixes ahead into: about half a second, a power of two as the mixer expects.
	samples = log2pad( rate, 1 );

	sound_buffer = calloc( samples, sizeof( int16_t ) );
	if ( !sound_buffer )
		return qfalse;

	if ( desktop_sound_open( (uint32_t) rate, sound_buffer, (uint32_t) samples ) != 0 )
	{
		Com_Printf( "SNDDMA_Init: no Audio stream; sound is off\n" );
		free( sound_buffer );
		sound_buffer = NULL;
		return qfalse;
	}

	dma.channels = 2;
	dma.samples = samples;
	dma.fullsamples = samples / 2;
	dma.submission_chunk = 1;
	dma.samplebits = 16;
	dma.isfloat = 0;
	dma.speed = rate;
	dma.buffer = (byte *) sound_buffer;
	dma.driver = "Audio";
	return qtrue;
}


int SNDDMA_GetDMAPos( void )
{
	return (int) desktop_sound_position();
}


void SNDDMA_BeginPainting( void )
{
	desktop_sound_lock();
}


void SNDDMA_Submit( void )
{
	desktop_sound_unlock();
}


void SNDDMA_Shutdown( void )
{
	desktop_sound_close();
	free( sound_buffer );
	sound_buffer = NULL;
	dma.buffer = NULL;
}
