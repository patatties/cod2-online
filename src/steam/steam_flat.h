/*
 * steam_flat.h - hand-written declarations for the subset of the Steamworks
 * flat API (steam_api.dll, x86) that CoD2 Online uses.
 *
 * There are no SDK headers in this repo on purpose. Everything here was
 * declared from the public Steamworks documentation
 * (partner.steamgames.com/doc/api), the export table of the shipped
 * steam_api.dll (dumpbin /exports) and the Steamworks.NET struct mirrors.
 * See docs/STEAM.md, "Sources and layouts".
 *
 * Calling convention: every flat export is plain __cdecl (S_API has no
 * calltype). C++ references in the flat API are pointers here. C++ `bool`
 * is one byte returned in AL, which matches MSVC C `bool` (<stdbool.h>).
 *
 * Packing: on Windows the SDK packs callback structs with pack(8)
 * (VALVE_CALLBACK_PACK_LARGE), which equals MSVC's natural x86 layout, so
 * 64-bit fields are 8-aligned. SteamNetworkingIPAddr / SteamNetworkingIdentity
 * are pack(1). Static asserts in cod2steam.c pin every offset we rely on.
 */
#ifndef COD2_STEAM_FLAT_H
#define COD2_STEAM_FLAT_H

#include <stdint.h>
#include <stdbool.h>

#define SCALL __cdecl

typedef int32_t  HSteamPipe;
typedef int32_t  HSteamUser;
typedef uint64_t SteamAPICall_t;
typedef void     ISteamX;           /* opaque interface pointer */

/* ESteamAPIInitResult */
#define k_ESteamAPIInitResult_OK 0

/* ELobbyType */
#define k_ELobbyTypePrivate     0
#define k_ELobbyTypeFriendsOnly 1
#define k_ELobbyTypePublic      2

/* ELobbyComparison */
#define k_ELobbyComparisonEqual 0
/* ELobbyDistanceFilter */
#define k_ELobbyDistanceFilterWorldwide 3
/* EChatRoomEnterResponse */
#define k_EChatRoomEnterResponseSuccess 1
/* EFriendFlags */
#define k_EFriendFlagImmediate 0x04
/* EResult */
#define k_EResultOK 1
/* SteamNetworking send flags */
#define k_nSteamNetworkingSend_Unreliable              0
#define k_nSteamNetworkingSend_NoNagle                 1
#define k_nSteamNetworkingSend_NoDelay                 4
#define k_nSteamNetworkingSend_AutoRestartBrokenSession 32

/* Callback ids (k_iSteam*Callbacks + n) */
#define CB_SteamAPICallCompleted                703  /* 700 + 3 */
#define CB_GameLobbyJoinRequested               333  /* 300 + 33 */
#define CB_GameRichPresenceJoinRequested        337  /* 300 + 37 */
#define CB_LobbyEnter                           504  /* 500 + 4 */
#define CB_LobbyDataUpdate                      505  /* 500 + 5 */
#define CB_LobbyMatchList                       510  /* 500 + 10 */
#define CB_LobbyCreated                         513  /* 500 + 13 */
#define CB_SteamNetworkingMessagesSessionRequest 1251 /* 1250 + 1 */
#define CB_SteamNetworkingMessagesSessionFailed  1252 /* 1250 + 2 */

#pragma pack(push, 8)

typedef struct CallbackMsg_t {
    HSteamUser m_hSteamUser;
    int        m_iCallback;
    uint8_t   *m_pubParam;
    int        m_cubParam;
} CallbackMsg_t;                                  /* 16 bytes on x86 */

typedef struct SteamAPICallCompleted_t {
    SteamAPICall_t m_hAsyncCall;
    int            m_iCallback;
    uint32_t       m_cubParam;
} SteamAPICallCompleted_t;                        /* 16 */

typedef struct LobbyCreated_t {
    int32_t  m_eResult;
    uint64_t m_ulSteamIDLobby;                    /* offset 8 */
} LobbyCreated_t;                                 /* 16 */

typedef struct LobbyEnter_t {
    uint64_t m_ulSteamIDLobby;
    uint32_t m_rgfChatPermissions;
    bool     m_bLocked;
    uint32_t m_EChatRoomEnterResponse;            /* offset 16 */
} LobbyEnter_t;                                   /* 24 */

typedef struct LobbyDataUpdate_t {
    uint64_t m_ulSteamIDLobby;
    uint64_t m_ulSteamIDMember;
    uint8_t  m_bSuccess;
} LobbyDataUpdate_t;                              /* 24 */

typedef struct LobbyMatchList_t {
    uint32_t m_nLobbiesMatching;
} LobbyMatchList_t;                               /* 4 */

typedef struct GameLobbyJoinRequested_t {
    uint64_t m_steamIDLobby;
    uint64_t m_steamIDFriend;
} GameLobbyJoinRequested_t;                       /* 16 */

typedef struct GameRichPresenceJoinRequested_t {
    uint64_t m_steamIDFriend;
    char     m_rgchConnect[256];
} GameRichPresenceJoinRequested_t;                /* 264 */

typedef struct FriendGameInfo_t {
    uint64_t m_gameID;                            /* CGameID; low 24 bits = AppID */
    uint32_t m_unGameIP;
    uint16_t m_usGamePort;
    uint16_t m_usQueryPort;
    uint64_t m_steamIDLobby;                      /* offset 16 */
} FriendGameInfo_t;                               /* 24 */

#pragma pack(pop)

/* pack(1) in the SDK. We never touch its fields: it is only built/read via
 * the SteamAPI_SteamNetworkingIdentity_* helpers. */
typedef struct SteamNetworkingIdentity {
    uint8_t opaque[136];
} SteamNetworkingIdentity;

#pragma pack(push, 8)
typedef struct SteamNetworkingMessage_t {
    void    *m_pData;                             /* 0 */
    int      m_cbSize;                            /* 4 */
    uint32_t m_conn;                              /* 8 */
    SteamNetworkingIdentity m_identityPeer;       /* 12 (pack(1) member) */
    int64_t  m_nConnUserData;                     /* 152 */
    int64_t  m_usecTimeReceived;                  /* 160 */
    int64_t  m_nMessageNumber;                    /* 168 */
    void    *m_pfnFreeData;                       /* 176 */
    void    *m_pfnRelease;                        /* 180 */
    int      m_nChannel;                          /* 184 */
    int      m_nFlags;                            /* 188 */
    int64_t  m_nUserData;                         /* 192 */
    uint16_t m_idxLane;                           /* 200 */
    uint16_t _pad1__;
} SteamNetworkingMessage_t;                       /* 208 */
#pragma pack(pop)

/* Opaque 512-byte blob in the SDK. */
typedef struct SteamNetworkPingLocation_t { uint8_t m_data[512]; } SteamNetworkPingLocation_t;
#define k_cchMaxSteamNetworkingPingLocationString 1024

/* ---- Function pointer table, filled by GetProcAddress ------------------- */
typedef struct steam_flat {
    /* core */
    bool      (SCALL *IsSteamRunning)(void);
    int       (SCALL *InitFlat)(char *errMsg1024);
    void      (SCALL *Shutdown)(void);
    HSteamPipe(SCALL *GetHSteamPipe)(void);
    void      (SCALL *MD_Init)(void);
    void      (SCALL *MD_RunFrame)(HSteamPipe);
    bool      (SCALL *MD_GetNextCallback)(HSteamPipe, CallbackMsg_t *);
    void      (SCALL *MD_FreeLastCallback)(HSteamPipe);
    bool      (SCALL *MD_GetAPICallResult)(HSteamPipe, SteamAPICall_t, void *, int, int, bool *);

    /* accessors */
    ISteamX *(SCALL *SteamMatchmaking)(void);
    ISteamX *(SCALL *SteamFriends)(void);
    ISteamX *(SCALL *SteamUser)(void);
    ISteamX *(SCALL *SteamUtils)(void);
    ISteamX *(SCALL *SteamNetworkingMessages)(void);
    ISteamX *(SCALL *SteamNetworkingUtils)(void);

    /* ISteamMatchmaking */
    SteamAPICall_t (SCALL *MM_CreateLobby)(ISteamX *, int eLobbyType, int cMaxMembers);
    SteamAPICall_t (SCALL *MM_JoinLobby)(ISteamX *, uint64_t lobby);
    void     (SCALL *MM_LeaveLobby)(ISteamX *, uint64_t lobby);
    SteamAPICall_t (SCALL *MM_RequestLobbyList)(ISteamX *);
    void     (SCALL *MM_AddStringFilter)(ISteamX *, const char *key, const char *val, int cmp);
    void     (SCALL *MM_AddDistanceFilter)(ISteamX *, int dist);
    void     (SCALL *MM_AddResultCountFilter)(ISteamX *, int n);
    uint64_t (SCALL *MM_GetLobbyByIndex)(ISteamX *, int i);
    const char *(SCALL *MM_GetLobbyData)(ISteamX *, uint64_t lobby, const char *key);
    bool     (SCALL *MM_SetLobbyData)(ISteamX *, uint64_t lobby, const char *key, const char *val);
    bool     (SCALL *MM_RequestLobbyData)(ISteamX *, uint64_t lobby);
    uint64_t (SCALL *MM_GetLobbyOwner)(ISteamX *, uint64_t lobby);
    bool     (SCALL *MM_SetLobbyType)(ISteamX *, uint64_t lobby, int eLobbyType);
    bool     (SCALL *MM_SetLobbyJoinable)(ISteamX *, uint64_t lobby, bool joinable);

    /* ISteamFriends */
    const char *(SCALL *FR_GetPersonaName)(ISteamX *);
    const char *(SCALL *FR_GetFriendPersonaName)(ISteamX *, uint64_t id);
    bool     (SCALL *FR_SetRichPresence)(ISteamX *, const char *key, const char *val);
    void     (SCALL *FR_ClearRichPresence)(ISteamX *);
    int      (SCALL *FR_GetFriendCount)(ISteamX *, int flags);
    uint64_t (SCALL *FR_GetFriendByIndex)(ISteamX *, int i, int flags);
    bool     (SCALL *FR_GetFriendGamePlayed)(ISteamX *, uint64_t id, FriendGameInfo_t *out);
    bool     (SCALL *FR_HasFriend)(ISteamX *, uint64_t id, int flags);
    void     (SCALL *FR_ActivateGameOverlayInviteDialog)(ISteamX *, uint64_t lobby);

    /* ISteamUser / ISteamUtils */
    uint64_t (SCALL *US_GetSteamID)(ISteamX *);
    bool     (SCALL *US_BLoggedOn)(ISteamX *);
    uint32_t (SCALL *UT_GetAppID)(ISteamX *);

    /* ISteamNetworkingMessages */
    int      (SCALL *NM_SendMessageToUser)(ISteamX *, const SteamNetworkingIdentity *, const void *, uint32_t, int flags, int channel);
    int      (SCALL *NM_ReceiveMessagesOnChannel)(ISteamX *, int channel, SteamNetworkingMessage_t **out, int max);
    bool     (SCALL *NM_AcceptSessionWithUser)(ISteamX *, const SteamNetworkingIdentity *);
    bool     (SCALL *NM_CloseSessionWithUser)(ISteamX *, const SteamNetworkingIdentity *);

    /* ISteamNetworkingUtils */
    void     (SCALL *NU_InitRelayNetworkAccess)(ISteamX *);
    float    (SCALL *NU_GetLocalPingLocation)(ISteamX *, SteamNetworkPingLocation_t *);
    void     (SCALL *NU_ConvertPingLocationToString)(ISteamX *, const SteamNetworkPingLocation_t *, char *, int);
    bool     (SCALL *NU_ParsePingLocationString)(ISteamX *, const char *, SteamNetworkPingLocation_t *);
    int      (SCALL *NU_EstimatePingTimeFromLocalHost)(ISteamX *, const SteamNetworkPingLocation_t *);

    /* value-type helpers */
    void     (SCALL *ID_Clear)(SteamNetworkingIdentity *);
    void     (SCALL *ID_SetSteamID64)(SteamNetworkingIdentity *, uint64_t);
    uint64_t (SCALL *ID_GetSteamID64)(SteamNetworkingIdentity *);
    void     (SCALL *MSG_Release)(SteamNetworkingMessage_t *);
} steam_flat;

#endif
