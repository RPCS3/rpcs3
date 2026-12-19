#include "stdafx.h"
#include "Emu/Cell/PPUCallback.h"
#include "Emu/Cell/Modules/cellSysutil.h"
#include "Emu/Cell/Modules/cellSysutilAvc2.h"
#include "Emu/IdManager.h"
#include "Emu/NP/np_handler.h"
#include "Emu/NP/np_helpers.h"
#include "Emu/NP/np_structs_extra.h"
#include "Emu/NP/pb_helpers.h"
#include "Emu/NP/signaling_handler.h"
#include "Emu/NP/ip_address.h"

LOG_CHANNEL(rpcn_log, "rpcn");

namespace np
{
	void np_handler::notif_user_joined_room(vec_stream& noti)
	{
		auto notification = noti.get_protobuf<np2_structs::NotificationUserJoinedRoom>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty UserJoinedRoom notification");
			return;
		}

		ensure(notification->has_update_info());

		const u32 event_key = get_event_key();
		const auto [include_onlinename, include_avatarurl] = get_match2_context_options(room_event_cb_ctx);
		const auto room_id = notification->room_id();

		auto& edata      = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_RoomMemberUpdateInfo, sizeof(SceNpMatching2RoomMemberUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2RoomMemberUpdateInfo*>(edata.data());
		RoomMemberUpdateInfo_to_SceNpMatching2RoomMemberUpdateInfo(edata, notification->update_info(), notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		// Ensures we do not call the callback if the room is not in the cache(ie we left the room already)
		if (!np_cache.add_member(room_id, notif_data->roomMemberDataInternal.get_ptr()))
		{
			get_match2_event(event_key, 0, 0);
			return;
		}

		rpcn_log.notice("Received notification that user %s(%d) joined the room(%d)", np::npid_to_string(notif_data->roomMemberDataInternal->userInfo.npId), notif_data->roomMemberDataInternal->memberId, room_id);
		extra_nps::print_SceNpMatching2RoomMemberDataInternal(notif_data->roomMemberDataInternal.get_ptr());

		// We initiate signaling if necessary
		if (notification->has_signaling())
		{
			const auto& signaling_info = notification->signaling();
			const u32 addr_p2p = register_ip(signaling_info.ip());
			const u16 port_p2p = signaling_info.port().value();

			const u16 member_id = notif_data->roomMemberDataInternal->memberId;
			const SceNpId& npid = notif_data->roomMemberDataInternal->userInfo.npId;

			rpcn_log.notice("Join notification told to connect to member(%d=%s) of room(%d): %s:%d", member_id, np::npid_to_string(npid), room_id, ip_to_string(addr_p2p), port_p2p);

			// Attempt Signaling
			auto& sigh = g_fxo->get<named_thread<signaling_handler>>();
			const u32 conn_id = sigh.init_sig2(npid, room_id, member_id);
			sigh.start_sig(conn_id, addr_p2p, port_p2p);
		}

		if (room_event_cb)
		{
			sysutil_register_cb([room_event_cb = this->room_event_cb, room_id, event_key, room_event_cb_ctx = this->room_event_cb_ctx, room_event_cb_arg = this->room_event_cb_arg, size = edata.size()](ppu_thread& cb_ppu) -> s32
				{
					room_event_cb(cb_ppu, room_event_cb_ctx, room_id, SCE_NP_MATCHING2_ROOM_EVENT_MemberJoined, event_key, 0, size, room_event_cb_arg);
					return 0;
				});
		}
	}

	void np_handler::notif_user_left_room(vec_stream& noti)
	{
		u64 room_id       = noti.get<u64>();
		auto update_info = noti.get_protobuf<np2_structs::RoomMemberUpdateInfo>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty UserLeftRoom notification");
			return;
		}

		const u32 event_key = get_event_key();
		auto [include_onlinename, include_avatarurl] = get_match2_context_options(room_event_cb_ctx);

		auto& edata      = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_RoomMemberUpdateInfo, sizeof(SceNpMatching2RoomMemberUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2RoomMemberUpdateInfo*>(edata.data());
		RoomMemberUpdateInfo_to_SceNpMatching2RoomMemberUpdateInfo(edata, *update_info, notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		// Ensures we do not call the callback if the room is not in the cache(ie we left the room already)
		if (!np_cache.del_member(room_id, notif_data->roomMemberDataInternal->memberId))
		{
			get_match2_event(event_key, 0, 0);
			return;
		}

		rpcn_log.notice("Received notification that user %s(%d) left the room(%d)", np::npid_to_string(notif_data->roomMemberDataInternal->userInfo.npId), notif_data->roomMemberDataInternal->memberId, room_id);
		extra_nps::print_SceNpMatching2RoomMemberDataInternal(notif_data->roomMemberDataInternal.get_ptr());

		if (room_event_cb)
		{
			sysutil_register_cb([room_event_cb = this->room_event_cb, room_event_cb_ctx = this->room_event_cb_ctx, room_id, event_key, room_event_cb_arg = this->room_event_cb_arg, size = edata.size()](ppu_thread& cb_ppu) -> s32
				{
					room_event_cb(cb_ppu, room_event_cb_ctx, room_id, SCE_NP_MATCHING2_ROOM_EVENT_MemberLeft, event_key, 0, size, room_event_cb_arg);
					return 0;
				});
		}
	}

	void np_handler::notif_room_destroyed(vec_stream& noti)
	{
		u64 room_id       = noti.get<u64>();
		auto update_info = noti.get_protobuf<np2_structs::RoomUpdateInfo>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty RoomDestroyed notification");
			return;
		}

		const u32 event_key = get_event_key();

		auto& edata      = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_RoomUpdateInfo, sizeof(SceNpMatching2RoomUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2RoomUpdateInfo*>(edata.data());
		RoomUpdateInfo_to_SceNpMatching2RoomUpdateInfo(*update_info, notif_data);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received notification that room(%d) was destroyed", room_id);

		auto& sigh = g_fxo->get<named_thread<signaling_handler>>();
		sigh.disconnect_sig2_users(room_id);
		cellSysutilAvc2NotifyRoomDestroyed(room_id);

		if (room_event_cb)
		{
			sysutil_register_cb([room_event_cb = this->room_event_cb, room_event_cb_ctx = this->room_event_cb_ctx, room_id, event_key, room_event_cb_arg = this->room_event_cb_arg, size = edata.size()](ppu_thread& cb_ppu) -> s32
				{
					room_event_cb(cb_ppu, room_event_cb_ctx, room_id, SCE_NP_MATCHING2_ROOM_EVENT_RoomDestroyed, event_key, 0, size, room_event_cb_arg);
					return 0;
				});
		}
	}

	void np_handler::notif_updated_room_data_internal(vec_stream& noti)
	{
		SceNpMatching2RoomId room_id = noti.get<u64>();
		auto update_info = noti.get_protobuf<np2_structs::RoomDataInternalUpdateInfo>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty UpdatedRoomDataInternal notification");
			return;
		}

		const u32 event_key = get_event_key();
		auto [include_onlinename, include_avatarurl] = get_match2_context_options(room_event_cb_ctx);

		auto& edata      = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_RoomDataInternalUpdateInfo, sizeof(SceNpMatching2RoomDataInternalUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2RoomDataInternalUpdateInfo*>(edata.data());
		RoomDataInternalUpdateInfo_to_SceNpMatching2RoomDataInternalUpdateInfo(edata, *update_info, notif_data, npid, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		np_cache.insert_room(notif_data->newRoomDataInternal.get_ptr());

		extra_nps::print_SceNpMatching2RoomDataInternal(notif_data->newRoomDataInternal.get_ptr());

		rpcn_log.notice("Received notification that room(%d)'s data was updated", room_id);

		if (room_event_cb)
		{
			sysutil_register_cb([room_event_cb = this->room_event_cb, room_event_cb_ctx = this->room_event_cb_ctx, room_id, event_key, room_event_cb_arg = this->room_event_cb_arg, size = edata.size()](ppu_thread& cb_ppu) -> s32
				{
					room_event_cb(cb_ppu, room_event_cb_ctx, room_id, SCE_NP_MATCHING2_ROOM_EVENT_UpdatedRoomDataInternal, event_key, 0, size, room_event_cb_arg);
					return 0;
				});
		}
	}

	void np_handler::notif_updated_room_member_data_internal(vec_stream& noti)
	{
		SceNpMatching2RoomId room_id = noti.get<u64>();
		auto update_info = noti.get_protobuf<np2_structs::RoomMemberDataInternalUpdateInfo>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty UpdatedRoomMemberDataInternal notification");
			return;
		}

		const u32 event_key = get_event_key();
		auto [include_onlinename, include_avatarurl] = get_match2_context_options(room_event_cb_ctx);

		auto& edata      = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_RoomMemberDataInternalUpdateInfo, sizeof(SceNpMatching2RoomMemberDataInternalUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2RoomMemberDataInternalUpdateInfo*>(edata.data());
		RoomMemberDataInternalUpdateInfo_to_SceNpMatching2RoomMemberDataInternalUpdateInfo(edata, *update_info, notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		if (!np_cache.add_member(room_id, notif_data->newRoomMemberDataInternal.get_ptr()))
		{
			get_match2_event(event_key, 0, 0);
			return;
		}

		rpcn_log.notice("Received notification that user's %s(%d) room (%d) data was updated", np::npid_to_string(notif_data->newRoomMemberDataInternal->userInfo.npId), notif_data->newRoomMemberDataInternal->memberId, room_id);
		extra_nps::print_SceNpMatching2RoomMemberDataInternal(notif_data->newRoomMemberDataInternal.get_ptr());

		if (room_event_cb)
		{
			sysutil_register_cb([room_event_cb = this->room_event_cb, room_event_cb_ctx = this->room_event_cb_ctx, room_id, event_key, room_event_cb_arg = this->room_event_cb_arg, size = edata.size()](ppu_thread& cb_ppu) -> s32
				{
					room_event_cb(cb_ppu, room_event_cb_ctx, room_id, SCE_NP_MATCHING2_ROOM_EVENT_UpdatedRoomMemberDataInternal, event_key, 0, size, room_event_cb_arg);
					return 0;
				});
		}
	}

	void np_handler::notif_room_message_received(vec_stream& noti)
	{
		u64 room_id        = noti.get<u64>();
		u16 member_id      = noti.get<u16>();
		auto message_info = noti.get_protobuf<np2_structs::RoomMessageInfo>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty RoomMessageReceived notification");
			return;
		}

		const u32 cast_type = message_info->casttype().value();
		const int dst_size = message_info->dst_size();
		bool valid_destination = false;

		switch (cast_type)
		{
		case SCE_NP_MATCHING2_CASTTYPE_BROADCAST:
			valid_destination = dst_size == 0;
			break;
		case SCE_NP_MATCHING2_CASTTYPE_UNICAST:
		case SCE_NP_MATCHING2_CASTTYPE_MULTICAST_TEAM:
			valid_destination = dst_size == 1;
			break;
		case SCE_NP_MATCHING2_CASTTYPE_MULTICAST:
			valid_destination = dst_size > 0 && dst_size <= SCE_NP_MATCHING2_ROOM_MAX_SLOT;
			break;
		}

		if (!valid_destination || message_info->msg().size() > SCE_NP_MATCHING2_BIN_MSG_MAX_SIZE)
		{
			rpcn_log.error("Received malformed RoomMessageReceived notification");
			return;
		}

		const u32 event_key = get_event_key();
		auto [include_onlinename, include_avatarurl] = get_match2_context_options(room_event_cb_ctx);

		auto& edata      = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_RoomMessageInfo, sizeof(SceNpMatching2RoomMessageInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2RoomMessageInfo*>(edata.data());
		RoomMessageInfo_to_SceNpMatching2RoomMessageInfo(edata, *message_info, notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received notification of a room message from member(%d) in room(%d)", member_id, room_id);

		if (room_msg_cb)
		{
			sysutil_register_cb([room_msg_cb = this->room_msg_cb, room_msg_cb_ctx = this->room_msg_cb_ctx, room_id, member_id, event_key, room_msg_cb_arg = this->room_msg_cb_arg, size = edata.size()](ppu_thread& cb_ppu) -> s32
				{
					room_msg_cb(cb_ppu, room_msg_cb_ctx, room_id, member_id, SCE_NP_MATCHING2_ROOM_MSG_EVENT_Message, event_key, 0, size, room_msg_cb_arg);
					return 0;
				});
		}
	}

	void np_handler::notif_signaling_helper(vec_stream& noti)
	{
		auto matching_info = noti.get_protobuf<np2_structs::MatchingSignalingInfo>();

		if (noti.is_error() || !matching_info->has_addr() || matching_info->npid().empty() || matching_info->addr().ip().empty())
		{
			rpcn_log.error("Received faulty SignalingHelper notification");
			return;
		}

		SceNpId npid_p2p;
		string_to_npid(matching_info->npid(), npid_p2p);

		const u32 addr_p2p = register_ip(matching_info->addr().ip());
		const u16 port_p2p = matching_info->addr().port().value();

		auto& sigh = g_fxo->get<named_thread<signaling_handler>>();
		sigh.send_information_packets(addr_p2p, port_p2p, npid_p2p);
	}

	void np_handler::generic_gui_notification_handler(vec_stream& noti, std::string_view name, s32 notification_type)
	{
		auto update_info = noti.get_protobuf<np2_structs::MatchingRoomStatus>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty %s notification", name);
			return;
		}

		std::lock_guard lock(gui_notifications.mutex);

		if (!gui_notifications.current_gui_ctx_id)
			return;

		// Should the callback signaled depend on the room id and should we track if the context is the one that created/joined/left/etc the room?
		auto ctx = get_matching_context(gui_notifications.current_gui_ctx_id);
		ensure(ctx);
		const u32 req_id = gui_notifications.counter_req_id++;

		event_data edata(np_memory.allocate(MAX_SceNpMatchingRoomStatus_SIZE), sizeof(SceNpMatchingRoomStatus), MAX_SceNpMatchingRoomStatus_SIZE);
		auto* room_status = reinterpret_cast<SceNpMatchingRoomStatus*>(edata.data());
		MatchingRoomStatus_to_SceNpMatchingRoomStatus(edata, *update_info, room_status);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received GUI notification: %s", name);
		extra_nps::print_SceNpMatchingRoomStatus(room_status);

		switch (notification_type)
		{
		case SCE_NP_MATCHING_EVENT_ROOM_UPDATE_NEW_MEMBER:
			gui_cache.add_member(room_status->id, room_status->members.get_ptr(), true);
			break;
		case SCE_NP_MATCHING_EVENT_ROOM_UPDATE_MEMBER_LEAVE:
			gui_cache.del_member(room_status->id, room_status->members.get_ptr());
			break;
		case SCE_NP_MATCHING_EVENT_ROOM_DISAPPEARED:
			gui_cache.del_room(room_status->id);
			break;
		case SCE_NP_MATCHING_EVENT_ROOM_UPDATE_OWNER_CHANGE:
			gui_cache.add_member(room_status->id, room_status->members.get_ptr(), false);
			gui_cache.add_member(room_status->id, room_status->members->next.get_ptr(), false);
			break;
		case SCE_NP_MATCHING_EVENT_ROOM_KICKED:
			gui_cache.del_room(room_status->id);
			break;
		default:
			fmt::throw_exception("Unexpected notification type in generic_gui_notification_handler: 0x%08X", notification_type);
			break;
		}

		gui_notifications.list.emplace(std::make_pair(gui_notifications.current_gui_ctx_id, req_id), gui_notification{.event = notification_type, .edata = std::move(edata)});
		ctx->queue_callback(req_id, notification_type, 0);
	}

	void np_handler::notif_member_joined_room_gui(vec_stream& noti)
	{
		return generic_gui_notification_handler(noti, "MemberJoinedRoomGUI", SCE_NP_MATCHING_EVENT_ROOM_UPDATE_NEW_MEMBER);
	}

	void np_handler::notif_member_left_room_gui(vec_stream& noti)
	{
		return generic_gui_notification_handler(noti, "MemberLeftRoomGUI", SCE_NP_MATCHING_EVENT_ROOM_UPDATE_MEMBER_LEAVE);
	}

	void np_handler::notif_room_disappeared_gui(vec_stream& noti)
	{
		return generic_gui_notification_handler(noti, "RoomDisappearedGUI", SCE_NP_MATCHING_EVENT_ROOM_DISAPPEARED);
	}

	void np_handler::notif_room_owner_changed_gui(vec_stream& noti)
	{
		return generic_gui_notification_handler(noti, "RoomOwnerChangedGUI", SCE_NP_MATCHING_EVENT_ROOM_UPDATE_OWNER_CHANGE);
	}

	void np_handler::notif_user_kicked_gui(vec_stream& noti)
	{
		return generic_gui_notification_handler(noti, "UserKickedGUI", SCE_NP_MATCHING_EVENT_ROOM_KICKED);
	}

	void gui_epilog(const shared_ptr<matching_ctx>& ctx);

	void np_handler::notif_quickmatch_complete_gui(vec_stream& noti)
	{
		auto update_info = noti.get_protobuf<np2_structs::MatchingRoomStatus>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty QuickMatchCompleteGUI notification");
			return;
		}

		std::lock_guard lock(mutex_quickmatching);

		event_data edata(np_memory.allocate(MAX_SceNpMatchingJoinedRoomInfo_SIZE), sizeof(SceNpMatchingJoinedRoomInfo), MAX_SceNpMatchingJoinedRoomInfo_SIZE);
		auto* room_info = reinterpret_cast<SceNpMatchingJoinedRoomInfo*>(edata.data());
		MatchingRoomStatus_to_SceNpMatchingJoinedRoomInfo(edata, *update_info, room_info);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		extra_nps::print_SceNpMatchingJoinedRoomInfo(room_info);

		if (!pending_quickmatching.contains(room_info->room_status.id))
		{
			np_memory.free(edata.addr());
			return;
		}

		const u32 ctx_id = ::at32(pending_quickmatching, room_info->room_status.id);
		ensure(pending_quickmatching.erase(room_info->room_status.id) == 1);

		auto ctx = get_matching_context(ctx_id);

		if (!ctx)
		{
			np_memory.free(edata.addr());
			return;
		}

		gui_cache.add_room(room_info->room_status.id);

		for (auto cur_member = room_info->room_status.members; cur_member; cur_member = cur_member->next)
		{
			gui_cache.add_member(room_info->room_status.id, cur_member.get_ptr(), true);
		}

		set_gui_result(SCE_NP_MATCHING_GUI_EVENT_QUICK_MATCH, std::move(edata));
		ctx->queue_gui_callback(SCE_NP_MATCHING_GUI_EVENT_QUICK_MATCH, 0);
		gui_epilog(ctx);

		ctx->wakey = 1;
		ctx->wakey.notify_one();
	}

	void np_handler::queue_lobby_event(SceNpMatching2LobbyId lobby_id, SceNpMatching2Event event, u32 event_key, u32 size)
	{
		if (!lobby_event_cb)
		{
			get_match2_event(event_key, 0, 0);
			return;
		}

		sysutil_register_cb([lobby_event_cb = this->lobby_event_cb, lobby_event_cb_ctx = this->lobby_event_cb_ctx, lobby_id, event, event_key, lobby_event_cb_arg = this->lobby_event_cb_arg, size](ppu_thread& cb_ppu) -> s32
			{
				lobby_event_cb(cb_ppu, lobby_event_cb_ctx, lobby_id, event, event_key, 0, size, lobby_event_cb_arg);
				return 0;
			});
	}

	void np_handler::queue_lobby_message(SceNpMatching2LobbyId lobby_id, SceNpMatching2LobbyMemberId src_member_id, SceNpMatching2Event event, u32 event_key, u32 size)
	{
		if (!lobby_msg_cb)
		{
			get_match2_event(event_key, 0, 0);
			return;
		}

		sysutil_register_cb([lobby_msg_cb = this->lobby_msg_cb, lobby_msg_cb_ctx = this->lobby_msg_cb_ctx, lobby_id, src_member_id, event, event_key, lobby_msg_cb_arg = this->lobby_msg_cb_arg, size](ppu_thread& cb_ppu) -> s32
			{
				lobby_msg_cb(cb_ppu, lobby_msg_cb_ctx, lobby_id, src_member_id, event, event_key, 0, size, lobby_msg_cb_arg);
				return 0;
			});
	}

	void np_handler::notif_member_joined_lobby(vec_stream& noti)
	{
		auto notification = noti.get_protobuf<np2_structs::NotificationLobbyMemberUpdate>();

		if (noti.is_error() || !notification->has_updateinfo() || !notification->updateinfo().has_lobbymemberdatainternal())
		{
			rpcn_log.error("Received faulty MemberJoinedLobby notification");
			return;
		}

		const u64 lobby_id = notification->lobbyid();
		const u16 member_id = ::narrow<u16>(notification->updateinfo().lobbymemberdatainternal().memberid());

		{
			std::lock_guard lock(mutex_joined_lobbies);
			const auto it = joined_lobbies.find(lobby_id);
			if (it == joined_lobbies.end())
				return;

			it->second.members.insert(member_id);
		}

		const u32 event_key = get_event_key();
		const auto [include_onlinename, include_avatarurl] = get_match2_context_options(lobby_event_cb_ctx);

		auto& edata = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_LobbyMemberUpdateInfo, sizeof(SceNpMatching2LobbyMemberUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2LobbyMemberUpdateInfo*>(edata.data());
		LobbyMemberUpdateInfo_to_SceNpMatching2LobbyMemberUpdateInfo(edata, notification->updateinfo(), notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received notification that user %s(%d) joined the lobby(%d)", notification->updateinfo().lobbymemberdatainternal().userinfo().npid(), member_id, lobby_id);

		queue_lobby_event(lobby_id, SCE_NP_MATCHING2_LOBBY_EVENT_MemberJoined, event_key, edata.size());
	}

	void np_handler::notif_member_left_lobby(vec_stream& noti)
	{
		auto notification = noti.get_protobuf<np2_structs::NotificationLobbyMemberUpdate>();

		if (noti.is_error() || !notification->has_updateinfo() || !notification->updateinfo().has_lobbymemberdatainternal())
		{
			rpcn_log.error("Received faulty MemberLeftLobby notification");
			return;
		}

		const u64 lobby_id = notification->lobbyid();
		const u16 member_id = ::narrow<u16>(notification->updateinfo().lobbymemberdatainternal().memberid());

		{
			std::lock_guard lock(mutex_joined_lobbies);
			const auto it = joined_lobbies.find(lobby_id);
			if (it == joined_lobbies.end())
				return;

			it->second.members.erase(member_id);
		}

		const u32 event_key = get_event_key();
		const auto [include_onlinename, include_avatarurl] = get_match2_context_options(lobby_event_cb_ctx);

		auto& edata = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_LobbyMemberUpdateInfo, sizeof(SceNpMatching2LobbyMemberUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2LobbyMemberUpdateInfo*>(edata.data());
		LobbyMemberUpdateInfo_to_SceNpMatching2LobbyMemberUpdateInfo(edata, notification->updateinfo(), notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received notification that user %s(%d) left the lobby(%d)", notification->updateinfo().lobbymemberdatainternal().userinfo().npid(), member_id, lobby_id);

		queue_lobby_event(lobby_id, SCE_NP_MATCHING2_LOBBY_EVENT_MemberLeft, event_key, edata.size());
	}

	void np_handler::notif_updated_lobby_member_data_internal(vec_stream& noti)
	{
		auto notification = noti.get_protobuf<np2_structs::NotificationLobbyMemberDataInternalUpdate>();

		if (noti.is_error())
		{
			rpcn_log.error("Received faulty UpdatedLobbyMemberDataInternal notification");
			return;
		}

		const u64 lobby_id = notification->lobbyid();

		{
			std::lock_guard lock(mutex_joined_lobbies);
			if (!joined_lobbies.contains(lobby_id))
				return;
		}

		const u32 event_key = get_event_key();

		auto& edata = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_LobbyMemberDataInternalUpdateInfo, sizeof(SceNpMatching2LobbyMemberDataInternalUpdateInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2LobbyMemberDataInternalUpdateInfo*>(edata.data());
		LobbyMemberDataInternalUpdate_to_SceNpMatching2LobbyMemberDataInternalUpdateInfo(edata, *notification, notif_data);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received notification that member %d of lobby(%d) updated its data", notification->memberid(), lobby_id);

		queue_lobby_event(lobby_id, SCE_NP_MATCHING2_LOBBY_EVENT_UpdatedLobbyMemberDataInternal, event_key, edata.size());
	}

	void np_handler::notif_lobby_message_received(vec_stream& noti)
	{
		auto notification = noti.get_protobuf<np2_structs::NotificationLobbyMessage>();

		if (noti.is_error() || notification->msg().size() > SCE_NP_MATCHING2_CHAT_MSG_MAX_SIZE || notification->dst_size() > SCE_NP_MATCHING2_LOBBY_MAX_SLOT)
		{
			rpcn_log.error("Received faulty LobbyMessageReceived notification");
			return;
		}

		const u64 lobby_id = notification->lobbyid();

		{
			std::lock_guard lock(mutex_joined_lobbies);
			if (!joined_lobbies.contains(lobby_id))
				return;
		}

		const u32 event_key = get_event_key();
		const auto [include_onlinename, include_avatarurl] = get_match2_context_options(lobby_msg_cb_ctx);

		auto& edata = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_LobbyMessageInfo, sizeof(SceNpMatching2LobbyMessageInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2LobbyMessageInfo*>(edata.data());
		LobbyMessage_to_SceNpMatching2LobbyMessageInfo(edata, *notification, notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received notification of a lobby message from member(%d) in lobby(%d)", notification->srcmemberid(), lobby_id);

		queue_lobby_message(lobby_id, ::narrow<u16>(notification->srcmemberid()), SCE_NP_MATCHING2_LOBBY_MSG_EVENT_ChatMessage, event_key, edata.size());
	}

	void np_handler::notif_lobby_invitation_received(vec_stream& noti)
	{
		auto notification = noti.get_protobuf<np2_structs::NotificationLobbyInvitation>();

		if (noti.is_error() || notification->targetsession_size() > SCE_NP_MATCHING2_INVITATION_TARGET_SESSION_MAX ||
			notification->optdata().size() > SCE_NP_MATCHING2_INVITATION_OPTION_DATA_MAX_SIZE || notification->dst_size() > SCE_NP_MATCHING2_LOBBY_MAX_SLOT)
		{
			rpcn_log.error("Received faulty LobbyInvitationReceived notification");
			return;
		}

		const u64 lobby_id = notification->lobbyid();

		{
			std::lock_guard lock(mutex_joined_lobbies);
			if (!joined_lobbies.contains(lobby_id))
				return;
		}

		const u32 event_key = get_event_key();
		const auto [include_onlinename, include_avatarurl] = get_match2_context_options(lobby_msg_cb_ctx);

		auto& edata = allocate_req_result(event_key, SCE_NP_MATCHING2_EVENT_DATA_MAX_SIZE_LobbyInvitationInfo, sizeof(SceNpMatching2LobbyInvitationInfo));
		auto* notif_data = reinterpret_cast<SceNpMatching2LobbyInvitationInfo*>(edata.data());
		LobbyInvitation_to_SceNpMatching2LobbyInvitationInfo(edata, *notification, notif_data, include_onlinename, include_avatarurl);
		np_memory.shrink_allocation(edata.addr(), edata.size());

		rpcn_log.notice("Received a lobby invitation from member(%d) in lobby(%d)", notification->srcmemberid(), lobby_id);

		queue_lobby_message(lobby_id, ::narrow<u16>(notification->srcmemberid()), SCE_NP_MATCHING2_LOBBY_MSG_EVENT_Invitation, event_key, edata.size());
	}
} // namespace np
