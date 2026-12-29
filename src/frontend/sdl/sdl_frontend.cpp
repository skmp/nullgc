#include "sdl_frontend.h"
#include "gc/gc.h"
#include "gc/gc_config.h"
#include "gc/host/video_out.h"
#include "gc/host/audio_out.h"
#include "gc/host/pad_in.h"
#include "gc/host/pad_evdev.h"
#include "gc/host/shot.h"
#include <SDL.h>

#define WIN_W 640
#define WIN_H 480

static SDL_Window* window;
static SDL_Renderer* renderer;
static SDL_Texture* texture;
static u32 tex_w, tex_h;
static u32* frame;

//audio , opened on the first push (emulation thread) at its rate
static SDL_AudioDeviceID audio_dev;
static u32 audio_rate;
#define SDL_CHUNK 512//--audio-stretch : what the device takes at a time

//pads : keyboard + the first controller on port 1 , more controllers on 2..4
static SDL_GameController* ctrl[PAD_PORTS];

static void sdl_audio_push(const s16* lr, u32 frames, u32 rate)
{
	if (rate != audio_rate)
	{
		if (audio_dev)
			SDL_CloseAudioDevice(audio_dev);
		SDL_AudioSpec want, have;
		memset(&want, 0, sizeof(want));
		want.freq = (int)rate;
		want.format = AUDIO_S16SYS;
		want.channels = 2;
		want.samples = gc_cfg.audio_stretch ? SDL_CHUNK : 1024;
		audio_dev = SDL_OpenAudioDevice(0, 0, &want, &have, 0);
		audio_rate = rate;
		if (audio_dev)
			SDL_PauseAudioDevice(audio_dev, 0);
	}
	if (!audio_dev)
		return;
	//keep the latency bounded when the emulation runs ahead (unthrottled)
	if (SDL_GetQueuedAudioSize(audio_dev) > rate * 4 / 5)
		return;
	SDL_QueueAudio(audio_dev, lr, frames * 4);
}

static u32 sdl_audio_level()
{
	return audio_dev ? SDL_GetQueuedAudioSize(audio_dev) / 4 : 0;
}

static u8 axis8(s16 v, bool flip)
{
	s32 a = v / 256 + 128;
	if (flip)
		a = 255 - a;
	return (u8)(a < 0 ? 0 : a > 255 ? 255
	                                : a);
}

//the ports evdev feeds (--pad-map) are its alone
static void pads_update()
{
	const u8* k = SDL_GetKeyboardState(0);
	u32 evdev = pad_evdev_fed();
	for (u32 p = 0; p < PAD_PORTS; p++)
	{
		if (evdev & (1 << p))
			continue;
		pad_state s;
		memset(&s, 0, sizeof(s));
		s.stick_x = s.stick_y = s.cstick_x = s.cstick_y = 0x80;
		SDL_GameController* c = ctrl[p];
		if (c)
		{
			static const struct
			{
				SDL_GameControllerButton b;
				u16 bit;
			} bm[] = {
				{ SDL_CONTROLLER_BUTTON_A, PAD_A }, { SDL_CONTROLLER_BUTTON_B, PAD_B }, { SDL_CONTROLLER_BUTTON_X, PAD_X }, { SDL_CONTROLLER_BUTTON_Y, PAD_Y }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, PAD_Z }, { SDL_CONTROLLER_BUTTON_START, PAD_START }, { SDL_CONTROLLER_BUTTON_DPAD_UP, PAD_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, PAD_DOWN }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, PAD_LEFT }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, PAD_RIGHT }
			};
			for (u32 i = 0; i < sizeof(bm) / sizeof(bm[0]); i++)
				if (SDL_GameControllerGetButton(c, bm[i].b))
					s.buttons |= bm[i].bit;
			s.stick_x = axis8(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX), false);
			s.stick_y = axis8(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY), true);
			s.cstick_x = axis8(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTX), false);
			s.cstick_y = axis8(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY), true);
			//triggers 0..32767 , the digital click near the end
			s32 tl = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
			s32 tr = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
			s.trig_l = (u8)(tl < 0 ? 0 : tl >> 7);
			s.trig_r = (u8)(tr < 0 ? 0 : tr >> 7);
			if (tl > 30000)
				s.buttons |= PAD_L;
			if (tr > 30000)
				s.buttons |= PAD_R;
		}
		//keyboard on port 1 , on top of a controller there (keys win for the axes they move)
		if (p == 0)
		{
			static const struct
			{
				SDL_Scancode sc;
				u16 bit;
			} km[] = {
				{ SDL_SCANCODE_X, PAD_A }, { SDL_SCANCODE_Z, PAD_B }, { SDL_SCANCODE_S, PAD_X }, { SDL_SCANCODE_A, PAD_Y }, { SDL_SCANCODE_D, PAD_Z }, { SDL_SCANCODE_Q, PAD_L }, { SDL_SCANCODE_W, PAD_R }, { SDL_SCANCODE_RETURN, PAD_START }, { SDL_SCANCODE_T, PAD_UP }, { SDL_SCANCODE_G, PAD_DOWN }, { SDL_SCANCODE_F, PAD_LEFT }, { SDL_SCANCODE_H, PAD_RIGHT }
			};
			for (u32 i = 0; i < sizeof(km) / sizeof(km[0]); i++)
				if (k[km[i].sc])
					s.buttons |= km[i].bit;
			if (k[SDL_SCANCODE_LEFT])
				s.stick_x = 0x20;
			if (k[SDL_SCANCODE_RIGHT])
				s.stick_x = 0xE0;
			if (k[SDL_SCANCODE_UP])
				s.stick_y = 0xE0;
			if (k[SDL_SCANCODE_DOWN])
				s.stick_y = 0x20;
			if (k[SDL_SCANCODE_J])
				s.cstick_x = 0x20;
			if (k[SDL_SCANCODE_L])
				s.cstick_x = 0xE0;
			if (k[SDL_SCANCODE_I])
				s.cstick_y = 0xE0;
			if (k[SDL_SCANCODE_K])
				s.cstick_y = 0x20;
			if (s.buttons & PAD_L)
				s.trig_l = 0xFF;
			if (s.buttons & PAD_R)
				s.trig_r = 0xFF;
		}
		pad_set(p, &s);
	}
}

static void ctrl_add(int idx)
{
	if (!SDL_IsGameController(idx))
		return;
	for (u32 p = 0; p < PAD_PORTS; p++)
	{
		if (!ctrl[p])
		{
			ctrl[p] = SDL_GameControllerOpen(idx);
			return;
		}
	}
}

static void ctrl_remove(SDL_JoystickID id)
{
	for (u32 p = 0; p < PAD_PORTS; p++)
	{
		if (ctrl[p] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(ctrl[p])) == id)
		{
			SDL_GameControllerClose(ctrl[p]);
			ctrl[p] = 0;
		}
	}
}

//interlaced fields are woven into a frame of twice the lines (each field fills its own lines , the
//other field's lines stay from the last one) , progressive ones are shown as they are
static void show(const vo_frame* f)
{
	u32 w = f->f.width, h = f->f.height;
	if (w == 0 || h == 0)
		return;
	bool weave = f->f.interlaced && h * 2 <= VO_MAX_H;
	u32 th = weave ? h * 2 : h;
	if (w != tex_w || th != tex_h)
	{
		if (texture)
			SDL_DestroyTexture(texture);
		texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, th);
		tex_w = w;
		tex_h = th;
		memset(frame, 0, VO_MAX_W * VO_MAX_H * 4);
	}
	if (!texture)
		return;
	if (weave)
	{
		for (u32 y = 0; y < h; y++)
			vo_yuyv_to_xrgb(frame + (y * 2 + (f->f.field & 1)) * w, f->yuyv + y * w * 2, w, 1);
	}
	else
		vo_yuyv_to_xrgb(frame, f->yuyv, w, h);
	SDL_UpdateTexture(texture, 0, frame, w * 4);
	SDL_RenderClear(renderer);
	SDL_RenderCopy(renderer, texture, 0, 0);
	SDL_RenderPresent(renderer);
}

bool sdl_frontend_init()
{
	if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0)
	{
		printf("Couldn't initialize SDL: %s\n", SDL_GetError());
		return false;
	}

	window = SDL_CreateWindow("nullGC", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, WIN_W, WIN_H, SDL_WINDOW_RESIZABLE);
	if (window)
		renderer = SDL_CreateRenderer(window, -1, 0);
	if (!renderer)
	{
		printf("SDL window setup failed: %s\n", SDL_GetError());
		sdl_frontend_term();
		return false;
	}

	SDL_RenderSetLogicalSize(renderer, WIN_W, WIN_H);
	frame = (u32*)calloc(VO_MAX_W * VO_MAX_H, 4);
	vo_enable(true);
	vo_set_pacing(!gc_cfg.unthrottled);
	audio_sink_set(sdl_audio_push, 0, sdl_audio_level, SDL_CHUNK + 288);
	return true;
}

void sdl_frontend_run()
{
	u32 frames = 0;
	u32 lt = SDL_GetTicks();

	while (gc_running())
	{
		SDL_Event ev;
		//also paces the loop when there is no new frame
		if (SDL_WaitEventTimeout(&ev, 4))
		{
			do
			{
				if (ev.type == SDL_QUIT)
					gc_stop();
				else if (ev.type == SDL_KEYDOWN && !ev.key.repeat && (ev.key.keysym.scancode == SDL_SCANCODE_PRINTSCREEN || ev.key.keysym.scancode == SDL_SCANCODE_F12))
					shot_request();
				else if (ev.type == SDL_CONTROLLERDEVICEADDED)
					ctrl_add(ev.cdevice.which);
				else if (ev.type == SDL_CONTROLLERDEVICEREMOVED)
					ctrl_remove(ev.cdevice.which);
			}
			while (SDL_PollEvent(&ev));
		}
		pads_update();

		const vo_frame* f = vo_take();
		if (f)
		{
			show(f);
			frames++;
		}

		u32 nt = SDL_GetTicks();
		if (nt - lt >= 1000)
		{
			char temp[64];
			snprintf(temp, sizeof(temp), "nullGC - fps : %u", frames * 1000 / (nt - lt));
			SDL_SetWindowTitle(window, temp);
			lt = nt;
			frames = 0;
		}
	}
}

//after gc_waitend , the emulation thread no longer pushes audio
void sdl_frontend_term()
{
	vo_enable(false);
	vo_set_pacing(false);
	audio_sink_set(0);
	if (audio_dev)
		SDL_CloseAudioDevice(audio_dev);
	audio_dev = 0;
	audio_rate = 0;
	for (u32 p = 0; p < PAD_PORTS; p++)
	{
		if (ctrl[p])
			SDL_GameControllerClose(ctrl[p]);
		ctrl[p] = 0;
	}
	if (texture)
		SDL_DestroyTexture(texture);
	if (renderer)
		SDL_DestroyRenderer(renderer);
	if (window)
		SDL_DestroyWindow(window);
	texture = 0;
	renderer = 0;
	window = 0;
	tex_w = tex_h = 0;
	free(frame);
	frame = 0;
	SDL_Quit();
}
