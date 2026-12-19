#include "stdafx.h"
#include "Emu/System.h"
#include "Emu/IdManager.h"
#include "Emu/Cell/PPUModule.h"

#include "Emu/Cell/lv2/sys_event.h"
#include "Emu/Cell/lv2/sys_ppu_thread.h"
#include "Emu/Cell/Modules/sysPrxForUser.h"

LOG_CHANNEL(sys_io);

extern void cellPad_init();
extern void cellKb_init();
extern void cellMouse_init();

struct libio_sys_config
{
	shared_mutex mtx;
	s32 init_ctr = 0;
	u32 ppu_id = 0;
	u32 queue_id = 0;

	~libio_sys_config() noexcept
	{
	}

	void save_or_load(utils::serial& ar)
	{
		ar(init_ctr, ppu_id, queue_id);
	}
};

extern void sys_io_serialize(utils::serial& ar)
{
	// Do not assign a serialization tag for now, call it from cellPad serialization
	ensure(g_fxo->try_get<libio_sys_config>())->save_or_load(ar);
}

extern bool cellPad_NotifyStateChange(usz index, u64 state, bool lock = true, bool is_blocking = true);

void config_event_entry(ppu_thread& ppu)
{
	ppu.state += cpu_flag::wait;

	auto& cfg = *ensure(g_fxo->try_get<libio_sys_config>());

	if (!ppu.loaded_from_savestate)
	{
		// Ensure awake
		ppu.check_state();
	}

	const u32 queue_id = cfg.queue_id;
	auto queue = idm::get_unlocked<lv2_obj, lv2_event_queue>(queue_id);

	while (queue && sys_event_queue_receive(ppu, queue_id, vm::null, 0) == CELL_OK)
	{
		if (ppu.is_stopped())
		{
			ppu.state += cpu_flag::again;
			return;
		}

		// Some delay
		thread_ctrl::wait_for(100);

		// Wakeup
		ppu.check_state();
		ppu.state += cpu_flag::wait;

		const u64 arg1 = ppu.gpr[5];
		const u64 arg2 = ppu.gpr[6];
		const u64 arg3 = ppu.gpr[7];

		// TODO: Reverse-engineer proper event system

		if (arg1 == 1)
		{
			while (!cellPad_NotifyStateChange(arg2, arg3, true, false))
			{
				if (!queue->exists)
				{
					// Exit condition
					queue = null_ptr;
					break;
				}

				thread_ctrl::wait_for(100);
			}
		}
	}

	sys_io.notice("config_event_entry(): Exited with the following error code: %s", CellError{static_cast<u32>(ppu.gpr[3])});

	ppu_execute<&sys_ppu_thread_exit>(ppu, 0);
}

std::unique_lock<shared_mutex> lock_lv2_mutex_alike(shared_mutex& mtx, ppu_thread* ppu)
{
	std::unique_lock<shared_mutex> lock(mtx, std::defer_lock);

	while (!lock.try_lock())
	{
		if (ppu)
		{
			// Could not be acquired, put PPU to sleep
			lv2_obj::sleep(*ppu);
		}

		// Wait for unlock without owning the lock
		mtx.lock_unlock();

		if (ppu)
		{
			// Awake, still not owning
			ppu->check_state();
		}
	}

	return lock;
}

extern void send_sys_io_connect_event(usz index, u32 state)
{
	if (Emu.IsStarting() || Emu.IsReady())
	{
		cellPad_NotifyStateChange(index, state);
		return;
	}

	auto& cfg = g_fxo->get<libio_sys_config>();

	auto lock = lock_lv2_mutex_alike(cfg.mtx, cpu_thread::get_current<ppu_thread>());

	if (cfg.init_ctr)
	{
		if (auto port = idm::get_unlocked<lv2_obj, lv2_event_queue>(cfg.queue_id))
		{
			port->send(0, 1, index, state);
		}
	}
}

// Queues a connection event for each index before the event handler thread starts, when this call is the one to start it.
// The handler then finds them on its first receive, while sys_ppu_thread_start still holds a lower priority caller.
extern error_code sys_config_start_with_events(ppu_thread& ppu, const std::vector<usz>& indices, u32 state)
{
	sys_io.warning("sys_config_start_with_events(events=%d, state=0x%x)", indices.size(), state);

	auto& cfg = g_fxo->get<libio_sys_config>();

	auto lock = lock_lv2_mutex_alike(cfg.mtx, &ppu);

	const bool start_thread = cfg.init_ctr++ == 0;

	if (start_thread)
	{
		vm::var<u32> queue_id;
		vm::var<sys_event_queue_attribute_t> attr;
		attr->protocol = SYS_SYNC_PRIORITY;
		attr->type = SYS_PPU_QUEUE;
		attr->name_u64 = 0;

		ensure(CELL_OK == sys_event_queue_create(ppu, queue_id, attr, 0, 0x20));
		ppu.check_state();
		cfg.queue_id = *queue_id;
	}

	if (auto port = idm::get_unlocked<lv2_obj, lv2_event_queue>(cfg.queue_id))
	{
		for (const usz index : indices)
		{
			port->send(0, 1, index, state);
		}
	}

	if (start_thread)
	{
		// Run thread
		vm::var<u64> _tid;
		vm::var<char[]> _name = vm::make_str("_cfg_evt_hndlr");

		ensure(CELL_OK == ppu_execute<&sys_ppu_thread_create>(ppu, +_tid, g_fxo->get<ppu_function_manager>().func_addr(FIND_FUNC(config_event_entry)), 0, 512, 0x2000, SYS_PPU_THREAD_CREATE_JOINABLE, +_name));
		ppu.check_state();

		cfg.ppu_id = static_cast<u32>(*_tid);
	}

	return CELL_OK;
}

error_code sys_config_start(ppu_thread& ppu)
{
	return sys_config_start_with_events(ppu, {}, 0);
}

error_code sys_config_stop(ppu_thread& ppu)
{
	sys_io.warning("sys_config_stop()");

	auto& cfg = g_fxo->get<libio_sys_config>();

	auto lock = lock_lv2_mutex_alike(cfg.mtx, &ppu);

	if (cfg.init_ctr && cfg.init_ctr-- == 1)
	{
		ensure(CELL_OK == sys_event_queue_destroy(ppu, cfg.queue_id, SYS_EVENT_QUEUE_DESTROY_FORCE));
		ppu.check_state();
		ensure(CELL_OK == sys_ppu_thread_join(ppu, cfg.ppu_id, +vm::var<u64>{}));
	}
	else
	{
		// TODO: Unknown error
	}

	return CELL_OK;
}

error_code sys_config_add_service_listener()
{
	sys_io.todo("sys_config_add_service_listener()");
	return CELL_OK;
}

error_code sys_config_remove_service_listener()
{
	sys_io.todo("sys_config_remove_service_listener()");
	return CELL_OK;
}

error_code sys_config_register_io_error_handler()
{
	sys_io.todo("sys_config_register_io_error_handler()");
	return CELL_OK;
}

error_code sys_config_register_service()
{
	sys_io.todo("sys_config_register_service()");
	return CELL_OK;
}

error_code sys_config_unregister_io_error_handler()
{
	sys_io.todo("sys_config_unregister_io_error_handler()");
	return CELL_OK;
}

error_code sys_config_unregister_service()
{
	sys_io.todo("sys_config_unregister_service()");
	return CELL_OK;
}


error_code sys_io_10DA8DCC()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code sys_io_13ED2BA4()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code sys_io_5A2645AF()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code sys_io_5C016E79()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code sys_io_7009B738()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code sys_io_73BB2D74()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code sys_io_CCC785DF()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code cellPadDbgGetData()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code cellPadDbgLddRegisterController()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code cellPadDbgLddSetDataInsertMode()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

error_code cellPadDbgPeriphRegisterDevice()
{
	UNIMPLEMENTED_FUNC(sys_io);
	return CELL_OK;
}

DECLARE(ppu_module_manager::sys_io)("sys_io", []()
{
	static ppu_static_module sys_io_debug("sys_io_debug", []()
	{
		REG_FUNC(sys_io_debug, cellPadDbgGetData);
		REG_FUNC(sys_io_debug, cellPadDbgLddRegisterController);
		REG_FUNC(sys_io_debug, cellPadDbgLddSetDataInsertMode);
		REG_FUNC(sys_io_debug, cellPadDbgPeriphRegisterDevice);
	});

	cellPad_init();
	cellKb_init();
	cellMouse_init();

	REG_FUNC(sys_io, sys_config_start);
	REG_FUNC(sys_io, sys_config_stop);
	REG_FUNC(sys_io, sys_config_add_service_listener);
	REG_FUNC(sys_io, sys_config_remove_service_listener);
	REG_FUNC(sys_io, sys_config_register_io_error_handler);
	REG_FUNC(sys_io, sys_config_register_service);
	REG_FUNC(sys_io, sys_config_unregister_io_error_handler);
	REG_FUNC(sys_io, sys_config_unregister_service);
	REG_FNID(sys_io, 0x10DA8DCC, sys_io_10DA8DCC);
	REG_FNID(sys_io, 0x13ED2BA4, sys_io_13ED2BA4);
	REG_FNID(sys_io, 0x5A2645AF, sys_io_5A2645AF);
	REG_FNID(sys_io, 0x5C016E79, sys_io_5C016E79);
	REG_FNID(sys_io, 0x7009B738, sys_io_7009B738);
	REG_FNID(sys_io, 0x73BB2D74, sys_io_73BB2D74);
	REG_FNID(sys_io, 0xCCC785DF, sys_io_CCC785DF);

	REG_HIDDEN_FUNC(config_event_entry);
});
