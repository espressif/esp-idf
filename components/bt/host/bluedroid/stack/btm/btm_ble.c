/******************************************************************************
 *
 *  Copyright (C) 1999-2012 Broadcom Corporation
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

/******************************************************************************
 *
 *  This file contains functions for BLE device control utilities, and LE
 *  security functions.
 *
 ******************************************************************************/
#include "common/bt_target.h"

#include <string.h>

#include "stack/bt_types.h"
#include "stack/hcimsgs.h"
#include "stack/btu.h"
#include "btm_int.h"
#include "stack/btm_ble_api.h"
#include "stack/smp_api.h"
#include "l2c_int.h"
#include "stack/gap_api.h"
//#include "bt_utils.h"
#include "device/controller.h"
#include "btm_ble_pseudo.h"
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
#include "gatt_int.h"
#endif

//#define LOG_TAG "bt_btm_ble"
//#include "osi/include/log.h"
#if BLE_INCLUDED == TRUE
extern void BTM_UpdateAddrInfor(uint8_t addr_type, BD_ADDR bda);
#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE)
extern tBTM_STATUS BTM_BleStartExtAdvRestart(uint16_t handle);
extern bool btm_ble_inter_get(void);
#endif

#define BTM_BLE_CONN_COMP_EVT_LEN_LEGACY    18
#define BTM_BLE_CONN_COMP_EVT_LEN_ENHANCED  30
#if (BT_BLE_FEAT_PAWR_EN == TRUE)
#define BTM_BLE_CONN_COMP_EVT_LEN_ENH_V2    33
#endif // #if (BT_BLE_FEAT_PAWR_EN == TRUE)

static void btm_ble_parse_pawr_conn_handles(UINT8 **pp, BOOLEAN enhanced, BOOLEAN enhanced_v2,
                                            UINT8 *adv_handle, UINT16 *sync_handle)
{
    *adv_handle = L2C_BLE_PAWR_ADV_HANDLE_NONE;
    *sync_handle = L2C_BLE_PAWR_SYNC_HANDLE_NONE;
    /* Legacy and enhanced connection complete events both include CCA. */
    (*pp)++; /* Central_Clock_Accuracy */
#if (BT_BLE_FEAT_PAWR_EN == TRUE)
    if (enhanced && enhanced_v2) {
        STREAM_TO_UINT8(*adv_handle, *pp);
        STREAM_TO_UINT16(*sync_handle, *pp);
    }
#else
    UNUSED(enhanced);
    UNUSED(enhanced_v2);
#endif // #if (BT_BLE_FEAT_PAWR_EN == TRUE)
}

static BOOLEAN btm_ble_conn_comp_evt_len_valid(UINT16 evt_len, BOOLEAN enhanced, BOOLEAN enhanced_v2)
{
    UINT16 min_len = BTM_BLE_CONN_COMP_EVT_LEN_LEGACY;

    if (enhanced) {
        min_len = BTM_BLE_CONN_COMP_EVT_LEN_ENHANCED;
#if (BT_BLE_FEAT_PAWR_EN == TRUE)
        if (enhanced_v2) {
            min_len = BTM_BLE_CONN_COMP_EVT_LEN_ENH_V2;
        }
#endif // #if (BT_BLE_FEAT_PAWR_EN == TRUE)
    }

    if (evt_len < min_len) {
        BTM_TRACE_ERROR("%s: invalid evt_len %u (need >= %u), enhanced=%d enhanced_v2=%d",
                        __func__, evt_len, min_len, enhanced, enhanced_v2);
        return FALSE;
    }
    return TRUE;
}

BOOLEAN btm_ble_hci_evt_has_len(const char *tag, UINT16 evt_len, UINT16 min_len)
{
    if (evt_len >= min_len) {
        return TRUE;
    }
    if (min_len <= 1) {
        BTM_TRACE_ERROR("%s: invalid evt_len=%d", tag, evt_len);
    } else {
        BTM_TRACE_ERROR("%s: bad len %d", tag, evt_len);
    }
    return FALSE;
}

BOOLEAN btm_ble_hci_evt_has_ptr_status(const char *tag, const UINT8 *p, UINT16 evt_len)
{
    if (p != NULL && evt_len >= 1) {
        return TRUE;
    }
    BTM_TRACE_ERROR("%s: invalid params evt_len=%d", tag, evt_len);
    return FALSE;
}

#if SMP_INCLUDED == TRUE
#include "smp_int.h"
/* Parsed before async RPA resolve; used by btm_ble_resolve_random_addr_on_conn_cmpl(). */
static BOOLEAN s_conn_enhanced = FALSE;
static UINT8  s_conn_pawr_adv_handle  = L2C_BLE_PAWR_ADV_HANDLE_NONE;
static UINT16 s_conn_pawr_sync_handle = L2C_BLE_PAWR_SYNC_HANDLE_NONE;

extern BOOLEAN aes_cipher_msg_auth_code(BT_OCTET16 key, UINT8 *input, UINT16 length,
                                        UINT16 tlen, UINT8 *p_signature);
extern void smp_link_encrypted(BD_ADDR bda, UINT8 encr_enable);
extern BOOLEAN smp_proc_ltk_request(BD_ADDR bda);
#endif
extern void gatt_notify_enc_cmpl(BD_ADDR bd_addr);
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
static BOOLEAN btm_ble_make_conn_pseudo(UINT16 handle, BD_ADDR real_peer,
                                        tBLE_ADDR_TYPE peer_type, BD_ADDR pseudo_out);
static void btm_ble_pseudo_bringup_conn(UINT16 handle, UINT8 role,
                                        const BD_ADDR hash_peer, UINT8 hash_peer_type,
                                        const BD_ADDR fallback_bda, UINT8 bda_type,
                                        UINT16 conn_interval, UINT16 conn_latency,
                                        UINT16 conn_timeout, BOOLEAN match,
                                        const UINT8 *air_peer, UINT8 air_peer_type,
                                        UINT8 pawr_adv_handle, UINT16 pawr_sync_handle,
                                        const char *tag, BD_ADDR conn_index_bda_out);
static void btm_ble_pseudo_pick_peer_identity(tBTM_SEC_DEV_REC *p_rec, const BD_ADDR on_air,
                                              UINT8 on_air_type,
                                              BD_ADDR peer_out, UINT8 *p_peer_type);
extern tBTM_SEC_DEV_REC *btm_find_dev_by_identity_addr(BD_ADDR bd_addr, UINT8 addr_type);
#endif
/*******************************************************************************/
/* External Function to be called by other modules                             */
/*******************************************************************************/
/********************************************************
**
** Function         BTM_SecAddBleDevice
**
** Description      Add/modify device.  This function will be normally called
**                  during host startup to restore all required information
**                  for a LE device stored in the NVRAM.
**
** Parameters:      bd_addr          - BD address of the peer
**                  bd_name          - Name of the peer device.  NULL if unknown.
**                  dev_type         - Remote device's device type.
**                  addr_type        - LE device address type.
**                  auth_mode        - auth mode
**
** Returns          TRUE if added OK, else FALSE
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
BOOLEAN BTM_SecAddBleDevice (BD_ADDR bd_addr, BD_NAME bd_name, tBT_DEVICE_TYPE dev_type,
                             tBLE_ADDR_TYPE addr_type, UINT32 auth_mode)
{
    tBTM_SEC_DEV_REC  *p_dev_rec;
    tBTM_INQ_INFO      *p_info = NULL;

    BTM_TRACE_DEBUG ("%s dev_type=0x%x bd_addr="MACSTR"", __func__, dev_type, MAC2STR(bd_addr));
    p_dev_rec = btm_find_dev (bd_addr);

    if (!p_dev_rec) {
        /* There is no device record, allocate one.
         * If we can not find an empty spot for this one, let it fail. */
        if (list_length(btm_cb.p_sec_dev_rec_list) < BTM_SEC_MAX_DEVICE_RECORDS) {
            p_dev_rec = (tBTM_SEC_DEV_REC *)osi_malloc(sizeof(tBTM_SEC_DEV_REC));
            if (p_dev_rec) {
                list_append(btm_cb.p_sec_dev_rec_list, p_dev_rec);
                BTM_TRACE_DEBUG ("allocate a new dev rec idx=0x%x\n", list_length(btm_cb.p_sec_dev_rec_list));

                /* Mark this record as in use and initialize */
                memset (p_dev_rec, 0, sizeof (tBTM_SEC_DEV_REC));
                p_dev_rec->sec_flags = BTM_SEC_IN_USE;
                memcpy (p_dev_rec->bd_addr, bd_addr, BD_ADDR_LEN);
                p_dev_rec->hci_handle = BTM_GetHCIConnHandle (bd_addr, BT_TRANSPORT_BR_EDR);
                p_dev_rec->ble_hci_handle = BTM_GetHCIConnHandle (bd_addr, BT_TRANSPORT_LE);

                /* update conn params, use default value for background connection params */
                p_dev_rec->conn_params.min_conn_int     =
                    p_dev_rec->conn_params.max_conn_int     =
                        p_dev_rec->conn_params.supervision_tout =
                            p_dev_rec->conn_params.slave_latency    = BTM_BLE_CONN_PARAM_UNDEF;

                BTM_TRACE_DEBUG ("hci_handl=0x%x ",  p_dev_rec->ble_hci_handle );
            }
        }

        if (!p_dev_rec) {
            return (FALSE);
        }
    } else {
        BTM_TRACE_DEBUG("Device already exist");
    }

    memset(p_dev_rec->sec_bd_name, 0, sizeof(tBTM_BD_NAME));

    if (bd_name && bd_name[0]) {
        p_dev_rec->sec_flags |= BTM_SEC_NAME_KNOWN;
        BCM_STRLCPY_S ((char *)p_dev_rec->sec_bd_name, (char *)bd_name, BTM_MAX_REM_BD_NAME_LEN + 1);
    }
    p_dev_rec->device_type |= dev_type;
    p_dev_rec->ble.ble_addr_type = addr_type;
    p_dev_rec->ble.auth_mode = auth_mode;

    memcpy (p_dev_rec->ble.pseudo_addr, bd_addr, BD_ADDR_LEN);
    /* sync up with the Inq Data base*/
    p_info = BTM_InqDbRead(bd_addr);
    if (p_info) {
        p_info->results.ble_addr_type = p_dev_rec->ble.ble_addr_type ;
        p_info->results.device_type = p_dev_rec->device_type;
        BTM_TRACE_DEBUG ("InqDb  device_type =0x%x  addr_type=0x%x",
                         p_info->results.device_type, p_info->results.ble_addr_type);
    }
    return (TRUE);
}
#endif  ///SMP_INCLUDED == TRUE


/*******************************************************************************
**
** Function         BTM_SecAddBleKey
**
** Description      Add/modify LE device information.  This function will be
**                  normally called during host startup to restore all required
**                  information stored in the NVRAM.
**
** Parameters:      bd_addr          - BD address of the peer
**                  p_le_key         - LE key values.
**                  key_type         - LE SMP key type.
*
** Returns          TRUE if added OK, else FALSE
**
*******************************************************************************/
#if SMP_INCLUDED == TRUE
BOOLEAN BTM_SecAddBleKey (BD_ADDR bd_addr, tBTM_LE_KEY_VALUE *p_le_key, tBTM_LE_KEY_TYPE key_type)
{
    tBTM_SEC_DEV_REC  *p_dev_rec;
    p_dev_rec = btm_find_dev (bd_addr);

    if (!p_dev_rec || !p_le_key ||
            (key_type != BTM_LE_KEY_PENC && key_type != BTM_LE_KEY_PID &&
             key_type != BTM_LE_KEY_PCSRK && key_type != BTM_LE_KEY_LENC &&
             key_type != BTM_LE_KEY_LCSRK && key_type != BTM_LE_KEY_LID)) {
        BTM_TRACE_WARNING ("BTM_SecAddBleKey() Wrong Type, or No Device record \
                           for bdaddr: "MACSTR", key_type: %02x",
                           MAC2STR(bd_addr), key_type);
        return (FALSE);
    }

    BTM_TRACE_DEBUG ("BTM_SecAddLeKey()  BDA: "MACSTR", key_type: 0x%02x",
                     MAC2STR(bd_addr), key_type);

    btm_sec_save_le_key (bd_addr, key_type, p_le_key, FALSE);

#if (BLE_PRIVACY_SPT == TRUE)
    if (key_type == BTM_LE_KEY_PID || key_type == BTM_LE_KEY_LID) {
        btm_ble_resolving_list_load_dev (p_dev_rec);
    }
#endif


    return (TRUE);
}
#endif


/*******************************************************************************
**
** Function         BTM_BleLoadLocalKeys
**
** Description      Local local identity key, encryption root or sign counter.
**
** Parameters:      key_type: type of key, can be BTM_BLE_KEY_TYPE_ID, BTM_BLE_KEY_TYPE_ER
**                            or BTM_BLE_KEY_TYPE_COUNTER.
**                  p_key: pointer to the key.
*
** Returns          non2.
**
*******************************************************************************/
void BTM_BleLoadLocalKeys(UINT8 key_type, tBTM_BLE_LOCAL_KEYS *p_key)
{
    tBTM_DEVCB *p_devcb = &btm_cb.devcb;
    BTM_TRACE_DEBUG ("%s", __func__);
    if (p_key != NULL) {
        switch (key_type) {
        case BTM_BLE_KEY_TYPE_ID:
            memcpy(&p_devcb->id_keys, &p_key->id_keys, sizeof(tBTM_BLE_LOCAL_ID_KEYS));
            break;

        case BTM_BLE_KEY_TYPE_ER:
            memcpy(p_devcb->ble_encryption_key_value, p_key->er, sizeof(BT_OCTET16));
            break;

        default:
            BTM_TRACE_ERROR("unknown local key type: %d", key_type);
            break;
        }
    }
}

/*******************************************************************************
**
** Function         BTM_GetDeviceEncRoot
**
** Description      This function is called to read the local device encryption
**                  root.
**
** Returns          void
**                  the local device ER is copied into ble_encr_key_value
**
*******************************************************************************/
void BTM_GetDeviceEncRoot (BT_OCTET16 ble_encr_key_value)
{
    BTM_TRACE_DEBUG ("%s", __func__);
    memcpy (ble_encr_key_value, btm_cb.devcb.ble_encryption_key_value, BT_OCTET16_LEN);
}

/*******************************************************************************
**
** Function         BTM_GetDeviceIDRoot
**
** Description      This function is called to read the local device identity
**                  root.
**
** Returns          void
**                  the local device IR is copied into irk
**
*******************************************************************************/
void BTM_GetDeviceIDRoot (BT_OCTET16 irk)
{
    BTM_TRACE_DEBUG ("BTM_GetDeviceIDRoot ");

    memcpy (irk, btm_cb.devcb.id_keys.irk, BT_OCTET16_LEN);
}

/*******************************************************************************
**
** Function         BTM_GetDeviceDHK
**
** Description      This function is called to read the local device DHK.
**
** Returns          void
**                  the local device DHK is copied into dhk
**
*******************************************************************************/
void BTM_GetDeviceDHK (BT_OCTET16 dhk)
{
    BTM_TRACE_DEBUG ("BTM_GetDeviceDHK");
    memcpy (dhk, btm_cb.devcb.id_keys.dhk, BT_OCTET16_LEN);
}

/*******************************************************************************
**
** Function         BTM_ReadConnectionAddr
**
** Description      This function is called to get the local device address information
**                  .
**
** Returns          void
**
*******************************************************************************/
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
/*******************************************************************************
** Function         BTM_BleGetRealPeerByPseudo
**
** Description      Reverse map a Host pseudo address (as seen by the app in
**                  remote_bda for a dual-identity link) to the real peer
**                  identity. Returns TRUE if the pseudo is currently known.
*******************************************************************************/
BOOLEAN BTM_BleGetRealPeerByPseudo(BD_ADDR pseudo, BD_ADDR real_peer)
{
    return btm_ble_pseudo_to_real_peer(pseudo, real_peer);
}

/*******************************************************************************
** Function         BTM_BleGetConnIdentityByPseudo
**
** Description      Return the full identity (real peer + local identity and
**                  their address types) for a connected dual-identity link,
**                  keyed by the pseudo address the application sees.
**
** Returns          TRUE if the pseudo belongs to a finalized link.
*******************************************************************************/
BOOLEAN BTM_BleGetConnIdentityByPseudo(BD_ADDR pseudo, BD_ADDR peer, BD_ADDR local,
                                       UINT8 *peer_type, UINT8 *local_type)
{
    tBTM_BLE_CONN_IDENTITY ent;

    if (!btm_ble_conn_identity_get_by_pseudo(pseudo, &ent) || !ent.local_ready) {
        return FALSE;
    }
    if (peer) {
        memcpy(peer, ent.id.peer, BD_ADDR_LEN);
    }
    if (local) {
        memcpy(local, ent.id.local, BD_ADDR_LEN);
    }
    if (peer_type) {
        *peer_type = ent.id.peer_type;
    }
    if (local_type) {
        *local_type = ent.id.local_type;
    }
    return TRUE;
}

/*******************************************************************************
** Function         BTM_BleComputePseudoForIdentity
**
** Description      Recompute the deterministic Host pseudo for a (local, peer)
**                  identity pair. Lets the app target a bond section by its
**                  identity even when the link is no longer connected.
*******************************************************************************/
void BTM_BleComputePseudoForIdentity(BD_ADDR local, UINT8 local_type,
                                     BD_ADDR peer, UINT8 peer_type, BD_ADDR pseudo)
{
    tBLE_CONN_IDENTITY id;
    memset(&id, 0, sizeof(id));
    memcpy(id.local, local, BD_ADDR_LEN);
    memcpy(id.peer, peer, BD_ADDR_LEN);
    id.local_type = local_type;
    id.peer_type = peer_type;
    btm_ble_identity_to_pseudo(&id, pseudo);
}

/*******************************************************************************
** Function         BTM_BleMarkPseudoBond
**
** Description      Tag the device record for bd_addr as a pseudo-address bond
**                  so the BTM_LE_KEY_PID handler keeps its pseudo bd_addr and
**                  skips consolidation while loading bonds from NVS.
*******************************************************************************/
BOOLEAN BTM_BleMarkPseudoBond(BD_ADDR bd_addr)
{
    tBTM_SEC_DEV_REC *p_rec = btm_find_dev(bd_addr);
    if (p_rec == NULL) {
        BLE_PSEUDO_DBG("mark pseudo bond: no rec for " BLE_PSEUDO_BDA_FMT, BLE_PSEUDO_BDA(bd_addr));
        return FALSE;
    }
    p_rec->ble.is_pseudo_bond = TRUE;
    BLE_PSEUDO_DBG("mark pseudo bond: " BLE_PSEUDO_BDA_FMT, BLE_PSEUDO_BDA(bd_addr));
    return TRUE;
}
#endif

void BTM_ReadConnectionAddr (BD_ADDR remote_bda, BD_ADDR local_conn_addr, tBLE_ADDR_TYPE *p_addr_type)
{
    tACL_CONN       *p_acl = btm_bda_to_acl(remote_bda, BT_TRANSPORT_LE);

    if (p_acl == NULL) {
        BTM_TRACE_ERROR("No connection exist!");
        return;
    }
    memcpy(local_conn_addr, p_acl->conn_addr, BD_ADDR_LEN);
    * p_addr_type = p_acl->conn_addr_type;

    BTM_TRACE_DEBUG ("BTM_ReadConnectionAddr address type: %d addr: 0x%02x",
                     p_acl->conn_addr_type, p_acl->conn_addr[0]);
}

/*******************************************************************************
**
** Function         BTM_IsBleConnection
**
** Description      This function is called to check if the connection handle
**                  for an LE link
**
** Returns          TRUE if connection is LE link, otherwise FALSE.
**
*******************************************************************************/
BOOLEAN BTM_IsBleConnection (UINT16 conn_handle)
{
#if (BLE_INCLUDED == TRUE)
    tACL_CONN            *p;

    BTM_TRACE_API ("BTM_IsBleConnection: conn_handle: %d", conn_handle);

    p = btm_handle_to_acl(conn_handle);
    if (!p) {
        return FALSE;
    }
    return (p->transport == BT_TRANSPORT_LE);
#else
    return FALSE;
#endif
}

/*******************************************************************************
**
** Function         BTM_ReadRemoteConnectionAddr
**
** Description      This function is read the remote device address currently used
**
** Parameters     pseudo_addr: pseudo random address available
**                conn_addr:connection address used
**                p_addr_type : BD Address type, Public or Random of the address used
**
** Returns          BOOLEAN , TRUE if connection to remote device exists, else FALSE
**
*******************************************************************************/
BOOLEAN BTM_ReadRemoteConnectionAddr(BD_ADDR pseudo_addr, BD_ADDR conn_addr,
                                     tBLE_ADDR_TYPE *p_addr_type)
{
    BOOLEAN         st = TRUE;
#if (BLE_PRIVACY_SPT == TRUE)
    tACL_CONN       *p = btm_bda_to_acl (pseudo_addr, BT_TRANSPORT_LE);

    if (p == NULL) {
        BTM_TRACE_ERROR("BTM_ReadRemoteConnectionAddr can not find connection"
                        " with matching address");
        return FALSE;
    }

    memcpy(conn_addr, p->active_remote_addr, BD_ADDR_LEN);
    *p_addr_type = p->active_remote_addr_type;
#else
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev(pseudo_addr);

    memcpy(conn_addr, pseudo_addr, BD_ADDR_LEN);
    if (p_dev_rec != NULL) {
        *p_addr_type = p_dev_rec->ble.ble_addr_type;
    }
#endif
    return st;

}
/*******************************************************************************
**
** Function         BTM_SecurityGrant
**
** Description      This function is called to grant security process.
**
** Parameters       bd_addr - peer device bd address.
**                  res     - result of the operation BTM_SUCCESS if success.
**                            Otherwise, BTM_REPEATED_ATTEMPTS is too many attempts.
**
** Returns          None
**
*******************************************************************************/
void BTM_SecurityGrant(BD_ADDR bd_addr, UINT8 res)
{
#if SMP_INCLUDED == TRUE
    tSMP_STATUS res_smp = (res == BTM_SUCCESS) ? SMP_SUCCESS : SMP_REPEATED_ATTEMPTS;
    BTM_TRACE_DEBUG ("BTM_SecurityGrant");
    SMP_SecurityGrant(bd_addr, res_smp);
#endif
}

/*******************************************************************************
**
** Function         BTM_BlePasskeyReply
**
** Description      This function is called after Security Manager submitted
**                  passkey request to the application.
**
** Parameters:      bd_addr      - Address of the device for which passkey was requested
**                  res          - result of the operation BTM_SUCCESS if success
**                  key_len      - length in bytes of the Passkey
**                  p_passkey        - pointer to array with the passkey
**                  trusted_mask - bitwise OR of trusted services (array of UINT32)
**
*******************************************************************************/
void BTM_BlePasskeyReply (BD_ADDR bd_addr, UINT8 res, UINT32 passkey)
{
#if SMP_INCLUDED == TRUE
    tBTM_SEC_DEV_REC  *p_dev_rec = btm_find_dev (bd_addr);
    tSMP_STATUS      res_smp = (res == BTM_SUCCESS) ? SMP_SUCCESS : SMP_PASSKEY_ENTRY_FAIL;

    if (p_dev_rec == NULL) {
        BTM_TRACE_ERROR("Passkey reply to Unknown device");
        return;
    }
    if (res_smp == SMP_SUCCESS) {
        p_dev_rec->sec_flags   |= BTM_SEC_LE_AUTHENTICATED;
    }
    BTM_TRACE_DEBUG ("BTM_BlePasskeyReply");
    SMP_PasskeyReply(bd_addr, res_smp, passkey);
#endif
}

/*******************************************************************************
**
** Function         BTM_BleSetStaticPasskey
**
** Description      This function is called to set static passkey
**
**
** Parameters:      add          - set static passkey when add is TRUE
**                                 clear static passkey when add is FALSE
**                  passkey      - static passkey
**
**
*******************************************************************************/
void BTM_BleSetStaticPasskey(BOOLEAN add, UINT32 passkey)
{
#if SMP_INCLUDED == TRUE
    SMP_SetStaticPasskey(add, passkey);
#endif
}

/*******************************************************************************
**
** Function         BTM_BleConfirmReply
**
** Description      This function is called after Security Manager submitted
**                  numeric comparison request to the application.
**
** Parameters:      bd_addr      - Address of the device with which numeric
**                                 comparison was requested
**                  res          - comparison result BTM_SUCCESS if success
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
void BTM_BleConfirmReply (BD_ADDR bd_addr, UINT8 res)
{
    tBTM_SEC_DEV_REC  *p_dev_rec = btm_find_dev (bd_addr);
    tSMP_STATUS      res_smp = (res == BTM_SUCCESS) ? SMP_SUCCESS : SMP_PASSKEY_ENTRY_FAIL;

    if (p_dev_rec == NULL) {
        BTM_TRACE_ERROR("Passkey reply to Unknown device");
        return;
    }

    /* Only mark the link as authenticated when the user accepts the comparison;
     * a rejected/failed confirm must not raise the security level. */
    if (res_smp == SMP_SUCCESS) {
        p_dev_rec->sec_flags   |= BTM_SEC_LE_AUTHENTICATED;
    }
    BTM_TRACE_DEBUG ("%s\n", __func__);
    SMP_ConfirmReply(bd_addr, res_smp);
}
#endif  ///SMP_INCLUDED == TRUE

/*******************************************************************************
**
** Function         BTM_BleOobDataReply
**
** Description      This function is called to provide the OOB data for
**                  SMP in response to BTM_LE_OOB_REQ_EVT
**
** Parameters:      bd_addr     - Address of the peer device
**                  res         - result of the operation SMP_SUCCESS if success
**                  p_data      - simple pairing Randomizer  C.
**
*******************************************************************************/
void BTM_BleOobDataReply(BD_ADDR bd_addr, UINT8 res, UINT8 len, UINT8 *p_data)
{
#if SMP_INCLUDED == TRUE
    tSMP_STATUS res_smp = (res == BTM_SUCCESS) ? SMP_SUCCESS : SMP_OOB_FAIL;
    tBTM_SEC_DEV_REC  *p_dev_rec = btm_find_dev (bd_addr);

    BTM_TRACE_DEBUG ("BTM_BleOobDataReply");

    if (p_dev_rec == NULL) {
        BTM_TRACE_ERROR("BTM_BleOobDataReply() to Unknown device");
        return;
    }

    /* Ignore OOB data supplied for a device other than the one currently pairing. */
    if (memcmp(bd_addr, smp_cb.pairing_bda, BD_ADDR_LEN) != 0) {
        BTM_TRACE_ERROR("BTM_BleOobDataReply() - Wrong BD Addr");
        return;
    }

    if (res_smp == SMP_SUCCESS) {
        p_dev_rec->sec_flags |= BTM_SEC_LE_AUTHENTICATED;
    }
    SMP_OobDataReply(bd_addr, res_smp, len, p_data);
#endif
}

/*******************************************************************************
**
** Function         BTM_BleSecureConnectionOobDataReply
**
** Description      This function is called to provide the OOB data for
**                  SMP in response to BTM_LE_SC_OOB_REQ_EVT when secure connection
**
** Parameters:      bd_addr     - Address of the peer device
**                  p_c         - pointer to Confirmation
**                  p_r         - pointer to Randomizer
**
*******************************************************************************/
void BTM_BleSecureConnectionOobDataReply(BD_ADDR bd_addr, UINT8 *p_c, UINT8 *p_r)
{
#if SMP_INCLUDED == TRUE
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev (bd_addr);

    BTM_TRACE_DEBUG ("%s", __func__);

    if (p_dev_rec == NULL) {
        BTM_TRACE_ERROR("%s Unknown device", __func__);
        return;
    }

    p_dev_rec->sec_flags |= BTM_SEC_LE_AUTHENTICATED;

    tSMP_SC_OOB_DATA oob;
    memset(&oob, 0, sizeof(tSMP_SC_OOB_DATA));

    oob.peer_oob_data.present = true;
    memcpy(&oob.peer_oob_data.commitment, p_c, BT_OCTET16_LEN);
    memcpy(&oob.peer_oob_data.randomizer, p_r, BT_OCTET16_LEN);
    oob.peer_oob_data.addr_rcvd_from.type = p_dev_rec->ble.ble_addr_type;
    memcpy(oob.peer_oob_data.addr_rcvd_from.bda, bd_addr, BD_ADDR_LEN);

    SMP_SecureConnectionOobDataReply((UINT8 *)&oob);
#endif
}

/*******************************************************************************
**
** Function         BTM_BleSecureConnectionCreateOobData
**
** Description      This function is called to create the OOB data for
**                  SMP when secure connection
**
*******************************************************************************/
void BTM_BleSecureConnectionCreateOobData(void)
{
#if SMP_INCLUDED == TRUE
    BTM_TRACE_DEBUG ("%s", __func__);

    SMP_CreateLocalSecureConnectionsOobData();
#endif
}

/********************************************************
**
** Function         BTM_BleSetPrefConnParams
**
** Description      Set a peripheral's preferred connection parameters
**
** Parameters:      bd_addr          - BD address of the peripheral
**                  scan_interval: scan interval
**                  scan_window: scan window
**                  min_conn_int     - minimum preferred connection interval
**                  max_conn_int     - maximum preferred connection interval
**                  slave_latency    - preferred slave latency
**                  supervision_tout - preferred supervision timeout
**
** Returns          void
**
*******************************************************************************/
void BTM_BleSetPrefConnParams (BD_ADDR bd_addr,
                               UINT16 min_conn_int, UINT16 max_conn_int,
                               UINT16 slave_latency, UINT16 supervision_tout)
{
    tBTM_SEC_DEV_REC  *p_dev_rec = btm_find_or_alloc_dev (bd_addr);

    BTM_TRACE_API ("BTM_BleSetPrefConnParams min: %u  max: %u  latency: %u  \
                    tout: %u",
                   min_conn_int, max_conn_int, slave_latency, supervision_tout);

    if (BTM_BLE_ISVALID_PARAM(min_conn_int, BLE_CONN_INT_MIN_HOST_CHECK, BTM_BLE_CONN_INT_MAX) &&
            BTM_BLE_ISVALID_PARAM(max_conn_int, BLE_CONN_INT_MIN_HOST_CHECK, BTM_BLE_CONN_INT_MAX) &&
            BTM_BLE_ISVALID_PARAM(supervision_tout, BTM_BLE_CONN_SUP_TOUT_MIN, BTM_BLE_CONN_SUP_TOUT_MAX) &&
            (slave_latency <= BTM_BLE_CONN_LATENCY_MAX || slave_latency == BTM_BLE_CONN_PARAM_UNDEF) &&
            (min_conn_int == BTM_BLE_CONN_PARAM_UNDEF || max_conn_int == BTM_BLE_CONN_PARAM_UNDEF ||
             min_conn_int <= max_conn_int)) {
        if (min_conn_int != BTM_BLE_CONN_PARAM_UNDEF || max_conn_int != BTM_BLE_CONN_PARAM_UNDEF) {
            UINT16 eff_min = (min_conn_int != BTM_BLE_CONN_PARAM_UNDEF) ? min_conn_int : max_conn_int;
            UINT16 eff_max = (max_conn_int != BTM_BLE_CONN_PARAM_UNDEF) ? max_conn_int : min_conn_int;
            /* UNDEF falls back to the same defaults the store path writes below. */
            UINT16 eff_lat = (slave_latency != BTM_BLE_CONN_PARAM_UNDEF) ?
                             slave_latency : BTM_BLE_CONN_SLAVE_LATENCY_DEF;
            UINT16 eff_tout = (supervision_tout != BTM_BLE_CONN_PARAM_UNDEF) ?
                              supervision_tout : BTM_BLE_CONN_TIMEOUT_DEF;

            if (eff_min > eff_max ||
                    (UINT32)eff_tout * 4 <= (UINT32)(1 + eff_lat) * eff_max) {
                BTM_TRACE_ERROR("BTM_BleSetPrefConnParams: invalid parameter relationship");
                return;
            }
        }
        if (p_dev_rec) {
            /* expect conn int and stout and slave latency to be updated all together */
            if (min_conn_int != BTM_BLE_CONN_PARAM_UNDEF || max_conn_int != BTM_BLE_CONN_PARAM_UNDEF) {
                if (min_conn_int != BTM_BLE_CONN_PARAM_UNDEF) {
                    p_dev_rec->conn_params.min_conn_int = min_conn_int;
                } else {
                    p_dev_rec->conn_params.min_conn_int = max_conn_int;
                }

                if (max_conn_int != BTM_BLE_CONN_PARAM_UNDEF) {
                    p_dev_rec->conn_params.max_conn_int = max_conn_int;
                } else {
                    p_dev_rec->conn_params.max_conn_int = min_conn_int;
                }

                if (slave_latency != BTM_BLE_CONN_PARAM_UNDEF) {
                    p_dev_rec->conn_params.slave_latency = slave_latency;
                } else {
                    p_dev_rec->conn_params.slave_latency = BTM_BLE_CONN_SLAVE_LATENCY_DEF;
                }

                if (supervision_tout != BTM_BLE_CONN_PARAM_UNDEF) {
                    p_dev_rec->conn_params.supervision_tout = supervision_tout;
                } else {
                    p_dev_rec->conn_params.supervision_tout = BTM_BLE_CONN_TIMEOUT_DEF;
                }

            }

        } else {
            BTM_TRACE_ERROR("Unknown Device, setting rejected");
        }
    } else {
        BTM_TRACE_ERROR("Illegal Connection Parameters");
    }
}

/*******************************************************************************
**
** Function         BTM_ReadDevInfo
**
** Description      This function is called to read the device/address type
**                  of BD address.
**
** Parameter        remote_bda: remote device address
**                  p_dev_type: output parameter to read the device type.
**                  p_addr_type: output parameter to read the address type.
**
*******************************************************************************/
void BTM_ReadDevInfo (BD_ADDR remote_bda, tBT_DEVICE_TYPE *p_dev_type, tBLE_ADDR_TYPE *p_addr_type)
{
    tBTM_SEC_DEV_REC  *p_dev_rec = btm_find_dev (remote_bda);
    tBTM_INQ_INFO     *p_inq_info = BTM_InqDbRead(remote_bda);
    tBLE_ADDR_TYPE    temp_addr_type = (*p_addr_type);

    *p_addr_type = BLE_ADDR_PUBLIC;

    if (!p_dev_rec) {
        *p_dev_type = BT_DEVICE_TYPE_BREDR;
        /* Check with the BT manager if details about remote device are known */
        if (p_inq_info != NULL) {
            *p_dev_type = p_inq_info->results.device_type ;
            *p_addr_type = p_inq_info->results.ble_addr_type;
        } else {
            if(temp_addr_type <= BLE_ADDR_TYPE_MAX) {
                *p_addr_type = temp_addr_type;
            } else {
                /* unknown device, assume BR/EDR */
                BTM_TRACE_DEBUG ("btm_find_dev_type - unknown device, BR/EDR assumed");
            }
        }
    } else { /* there is a security device record existing */
        /* new inquiry result, overwrite device type in security device record */
        if (p_inq_info) {
            p_dev_rec->device_type          = p_inq_info->results.device_type;
            p_dev_rec->ble.ble_addr_type    = p_inq_info->results.ble_addr_type;
        }
        if (memcmp(p_dev_rec->bd_addr, remote_bda, BD_ADDR_LEN) == 0 &&
                memcmp(p_dev_rec->ble.pseudo_addr, remote_bda, BD_ADDR_LEN) == 0) {
            *p_dev_type = p_dev_rec->device_type;
            *p_addr_type = p_dev_rec->ble.ble_addr_type;
        } else if (memcmp(p_dev_rec->ble.pseudo_addr, bd_addr_null, BD_ADDR_LEN) != 0 &&
                memcmp(p_dev_rec->ble.pseudo_addr, remote_bda, BD_ADDR_LEN) == 0) {
            *p_dev_type = BT_DEVICE_TYPE_BLE;
            *p_addr_type = p_dev_rec->ble.ble_addr_type;
        } else { /* matching static address only */
            *p_dev_type = BT_DEVICE_TYPE_BREDR;
            *p_addr_type = BLE_ADDR_PUBLIC;
        }

    }

    BTM_TRACE_DEBUG ("btm_find_dev_type - device_type = %d addr_type = %d", *p_dev_type , *p_addr_type);
}
#endif  ///BLE_INCLUDED == TRUE

/*******************************************************************************
**
** Function         BTM_ReadConnectedTransportAddress
**
** Description      This function is called to read the paired device/address type of other device paired
**                  corresponding to the BD_address
**
** Parameter        remote_bda: remote device address, carry out the transport address
**                  transport: active transport
**
** Return           TRUE if an active link is identified; FALSE otherwise
**
*******************************************************************************/
BOOLEAN BTM_ReadConnectedTransportAddress(BD_ADDR remote_bda, tBT_TRANSPORT transport)
{
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev(remote_bda);

    /* if no device can be located, return */
    if (p_dev_rec == NULL) {
        memset(remote_bda, 0, BD_ADDR_LEN);
        return FALSE;
    }

    if (transport == BT_TRANSPORT_BR_EDR) {
        if (btm_bda_to_acl(p_dev_rec->bd_addr, transport) != NULL) {
            memcpy(remote_bda, p_dev_rec->bd_addr, BD_ADDR_LEN);
            return TRUE;
        } else if (p_dev_rec->device_type & BT_DEVICE_TYPE_BREDR) {
            memcpy(remote_bda, p_dev_rec->bd_addr, BD_ADDR_LEN);
        } else {
            memset(remote_bda, 0, BD_ADDR_LEN);
        }
        return FALSE;
    }
#if (BLE_INCLUDED == TRUE)
    if (transport == BT_TRANSPORT_LE) {
        memcpy(remote_bda, p_dev_rec->ble.pseudo_addr, BD_ADDR_LEN);
        if (btm_bda_to_acl(p_dev_rec->ble.pseudo_addr, transport) != NULL) {
            return TRUE;
        } else {
            return FALSE;
        }
    }
#endif  ///BLE_INCLUDED == TRUE
    return FALSE;
}

#if (BLE_INCLUDED == TRUE)
#if (BLE_42_DTM_TEST_EN == TRUE)
/*******************************************************************************
**
** Function         BTM_BleReceiverTest
**
** Description      This function is called to start the LE Receiver test
**
** Parameter       rx_freq - Frequency Range
**               p_cmd_cmpl_cback - Command Complete callback
**
*******************************************************************************/
void BTM_BleReceiverTest(UINT8 rx_freq, tBTM_DTM_CMD_CMPL_CBACK *p_cmd_cmpl_cback)
{
    btm_cb.devcb.p_le_test_cmd_cmpl_cb = p_cmd_cmpl_cback;

    if (btsnd_hcic_ble_receiver_test(rx_freq) == FALSE) {
        BTM_TRACE_ERROR("%s: Unable to Trigger LE receiver test", __FUNCTION__);
    }
}

/*******************************************************************************
**
** Function         BTM_BleTransmitterTest
**
** Description      This function is called to start the LE Transmitter test
**
** Parameter       tx_freq - Frequency Range
**                       test_data_len - Length in bytes of payload data in each packet
**                       packet_payload - Pattern to use in the payload
**                       p_cmd_cmpl_cback - Command Complete callback
**
*******************************************************************************/
void BTM_BleTransmitterTest(UINT8 tx_freq, UINT8 test_data_len,
                            UINT8 packet_payload, tBTM_DTM_CMD_CMPL_CBACK *p_cmd_cmpl_cback)
{
    btm_cb.devcb.p_le_test_cmd_cmpl_cb = p_cmd_cmpl_cback;
    if (btsnd_hcic_ble_transmitter_test(tx_freq, test_data_len, packet_payload) == FALSE) {
        BTM_TRACE_ERROR("%s: Unable to Trigger LE transmitter test", __FUNCTION__);
    }
}
#endif // #if (BLE_42_DTM_TEST_EN == TRUE)
#if ((BLE_42_DTM_TEST_EN == TRUE) || (BLE_50_DTM_TEST_EN == TRUE))
/*******************************************************************************
**
** Function         BTM_BleTestEnd
**
** Description      This function is called to stop the in-progress TX or RX test
**
** Parameter       p_cmd_cmpl_cback - Command complete callback
**
*******************************************************************************/
void BTM_BleTestEnd(tBTM_DTM_CMD_CMPL_CBACK *p_cmd_cmpl_cback)
{
    btm_cb.devcb.p_le_test_cmd_cmpl_cb = p_cmd_cmpl_cback;

    if (btsnd_hcic_ble_test_end() == FALSE) {
        BTM_TRACE_ERROR("%s: Unable to End the LE TX/RX test", __FUNCTION__);
    }
}

/*******************************************************************************
** Internal Functions
*******************************************************************************/
void btm_ble_test_command_complete(UINT8 *p, UINT16 len)
{
    tBTM_DTM_CMD_CMPL_CBACK *p_cb = btm_cb.devcb.p_le_test_cmd_cmpl_cb;

    btm_cb.devcb.p_le_test_cmd_cmpl_cb = NULL;

    if (p_cb) {
        (*p_cb)(p, len);
    }
}
#endif // #if ((BLE_42_DTM_TEST_EN == TRUE) || (BLE_50_DTM_TEST_EN == TRUE))

#if (BLE_50_DTM_TEST_EN == TRUE)
/*******************************************************************************
**
** Function         BTM_BleEnhancedReceiverTest
**
** Description      This function is called to start the LE Enhanced Receiver test
**
** Parameter       rx_freq - Frequency Range
**                 phy - The type of phy that receives data
**                 modulation_index - modulation index
**                 p_cmd_cmpl_cback - Command Complete callback
**
*******************************************************************************/
void BTM_BleEnhancedReceiverTest(UINT8 rx_freq, UINT8 phy, UINT8 modulation_index, tBTM_DTM_CMD_CMPL_CBACK *p_cmd_cmpl_cback)
{
    btm_cb.devcb.p_le_test_cmd_cmpl_cb = p_cmd_cmpl_cback;

    if (btsnd_hcic_ble_enhand_rx_test(rx_freq, phy, modulation_index) == FALSE) {
        BTM_TRACE_ERROR("%s: Unable to Trigger LE enhanced receiver test", __FUNCTION__);
    }
}

/*******************************************************************************
**
** Function         BTM_BleEnhancedTransmitterTest
**
** Description      This function is called to start the LE Enhanced Transmitter test
**
** Parameter       tx_freq - Frequency Range
**                 test_data_len - Length in bytes of payload data in each packet
**                 packet_payload - Pattern to use in the payload
**                 phy - The type of phy that sends data
**                 p_cmd_cmpl_cback - Command Complete callback
**
*******************************************************************************/
void BTM_BleEnhancedTransmitterTest(UINT8 tx_freq, UINT8 test_data_len,
                            UINT8 packet_payload, UINT8 phy, tBTM_DTM_CMD_CMPL_CBACK *p_cmd_cmpl_cback)
{
    btm_cb.devcb.p_le_test_cmd_cmpl_cb = p_cmd_cmpl_cback;
    if (btsnd_hcic_ble_enhand_tx_test(tx_freq, test_data_len, packet_payload, phy) == FALSE) {
        BTM_TRACE_ERROR("%s: Unable to Trigger LE enhanced transmitter test", __FUNCTION__);
    }
}
#endif // #if (BLE_50_DTM_TEST_EN == TRUE)

/*******************************************************************************
**
** Function         BTM_UseLeLink
**
** Description      This function is to select the underneath physical link to use.
**
** Returns          TRUE to use LE, FALSE use BR/EDR.
**
*******************************************************************************/
BOOLEAN BTM_UseLeLink (BD_ADDR bd_addr)
{
    tACL_CONN         *p;
    tBT_DEVICE_TYPE     dev_type;
    tBLE_ADDR_TYPE      addr_type = 0;
    BOOLEAN             use_le = FALSE;

    if ((p = btm_bda_to_acl(bd_addr, BT_TRANSPORT_BR_EDR)) != NULL) {
        return use_le;
    } else if ((p = btm_bda_to_acl(bd_addr, BT_TRANSPORT_LE)) != NULL) {
        use_le = TRUE;
    } else {
        BTM_ReadDevInfo(bd_addr, &dev_type, &addr_type);
        use_le = (dev_type == BT_DEVICE_TYPE_BLE);
    }
    return use_le;
}


/*******************************************************************************
**
** Function         BTM_SetBleDataLength
**
** Description      This function is to set maximum BLE transmission packet size
**
** Returns          BTM_SUCCESS if success; otherwise failed.
**
*******************************************************************************/
tBTM_STATUS BTM_SetBleDataLength(BD_ADDR bd_addr, UINT16 tx_pdu_length)
{
    tACL_CONN *p_acl = btm_bda_to_acl(bd_addr, BT_TRANSPORT_LE);

    BTM_TRACE_DEBUG("%s: tx_pdu_length =%d", __FUNCTION__, tx_pdu_length);

    if (!controller_get_interface()->supports_ble_packet_extension()) {
        BTM_TRACE_ERROR("%s failed, request not supported", __FUNCTION__);
        return BTM_CONTROL_LE_DATA_LEN_UNSUPPORTED;
    }

    if (p_acl != NULL) {
        if (!HCI_LE_DATA_LEN_EXT_SUPPORTED(p_acl->peer_le_features)) {
            BTM_TRACE_ERROR("%s failed, peer does not support request", __FUNCTION__);
            return BTM_PEER_LE_DATA_LEN_UNSUPPORTED;
        }

        if (tx_pdu_length > BTM_BLE_DATA_SIZE_MAX) {
            tx_pdu_length =  BTM_BLE_DATA_SIZE_MAX;
        } else if (tx_pdu_length < BTM_BLE_DATA_SIZE_MIN) {
            tx_pdu_length =  BTM_BLE_DATA_SIZE_MIN;
        }
        p_acl->data_len_updating = true;
        /* always set the TxTime to be max, as controller does not care for now */
        btsnd_hcic_ble_set_data_length(p_acl->hci_handle, tx_pdu_length,
                                       BTM_BLE_DATA_TX_TIME_MAX);

        return BTM_SUCCESS;
    } else {
        BTM_TRACE_ERROR("%s: Wrong mode: no LE link exist or LE not supported", __FUNCTION__);
        return BTM_WRONG_MODE;
    }
}

#if (SMP_INCLUDED == TRUE)
/*******************************************************************************
**
** Function         btm_ble_determine_security_act
**
** Description      This function checks the security of current LE link
**                  and returns the appropriate action that needs to be
**                  taken to achieve the required security.
**
** Parameter        is_originator - True if outgoing connection
**                  bdaddr: remote device address
**                  security_required: Security required for the service.
**
** Returns          The appropriate security action required.
**
*******************************************************************************/
tBTM_SEC_ACTION btm_ble_determine_security_act(BOOLEAN is_originator, BD_ADDR bdaddr, UINT16 security_required)
{
    tBTM_LE_AUTH_REQ auth_req = 0x00;

    if (is_originator)
    {
        if ((security_required & BTM_SEC_OUT_FLAGS) == 0 &&
                (security_required & BTM_SEC_OUT_MITM) == 0)
        {
            BTM_TRACE_DEBUG ("%s No security required for outgoing connection", __func__);
            return BTM_SEC_OK;
        }

        if (security_required & BTM_SEC_OUT_MITM) {
            auth_req |= BTM_LE_AUTH_REQ_MITM;
        }
    }
    else
    {
        if ((security_required & BTM_SEC_IN_FLAGS) == 0&& (security_required & BTM_SEC_IN_MITM) == 0)
        {
            BTM_TRACE_DEBUG ("%s No security required for incoming connection", __func__);
            return BTM_SEC_OK;
        }

        if (security_required & BTM_SEC_IN_MITM) {
            auth_req |= BTM_LE_AUTH_REQ_MITM;
        }
    }

    tBTM_BLE_SEC_REQ_ACT ble_sec_act = BTM_BLE_SEC_REQ_ACT_NONE;
    btm_ble_link_sec_check(bdaddr, auth_req, &ble_sec_act);

    BTM_TRACE_DEBUG ("%s ble_sec_act %d", __func__ , ble_sec_act);

    if (ble_sec_act == BTM_BLE_SEC_REQ_ACT_DISCARD) {
        return BTM_SEC_ENC_PENDING;
    }

    UINT8 sec_flag = 0;
    BTM_GetSecurityFlagsByTransport(bdaddr, &sec_flag, BT_TRANSPORT_LE);

    BOOLEAN is_link_encrypted = FALSE;
    BOOLEAN is_key_mitm = FALSE;
    if (sec_flag & (BTM_SEC_FLAG_ENCRYPTED| BTM_SEC_FLAG_LKEY_KNOWN))
    {
        if (sec_flag & BTM_SEC_FLAG_ENCRYPTED) {
            is_link_encrypted = TRUE;
        }

        if (sec_flag & BTM_SEC_FLAG_LKEY_AUTHED) {
            is_key_mitm = TRUE;
        }
    }

    if (auth_req & BTM_LE_AUTH_REQ_MITM)
    {
        if (!is_key_mitm)
        {
            return BTM_SEC_ENCRYPT_MITM;
        } else {
            if (is_link_encrypted) {
                return BTM_SEC_OK;
            } else {
                return BTM_SEC_ENCRYPT;
            }
        }
    } else {
        if (is_link_encrypted) {
            return BTM_SEC_OK;
        } else {
            return BTM_SEC_ENCRYPT_NO_MITM;
        }
    }

    return BTM_SEC_OK;
}

/*******************************************************************************
**
** Function         btm_ble_start_sec_check
**
** Description      This function is to check and set the security required for
**                  LE link for LE COC.
**
** Parameter        bdaddr: remote device address.
**                  psm : PSM of the LE COC service.
**                  is_originator: TRUE if outgoing connection.
**                  p_callback : Pointer to the callback function.
**                  p_ref_data : Pointer to be returned along with the callback.
**
** Returns          TRUE if link already meets the required security; otherwise FALSE.
**
*******************************************************************************/
BOOLEAN btm_ble_start_sec_check(BD_ADDR bd_addr, UINT16 psm, BOOLEAN is_originator,
                            tBTM_SEC_CALLBACK *p_callback, void *p_ref_data)
{
    /* Find the service record for the PSM */
    tBTM_SEC_SERV_REC *p_serv_rec = btm_sec_find_first_serv (is_originator, psm);

    /* If there is no application registered with this PSM do not allow connection */
    if (!p_serv_rec)
    {
        BTM_TRACE_WARNING ("%s PSM: %d no application registered", __func__, psm);
        (*p_callback) (bd_addr, BT_TRANSPORT_LE, p_ref_data, BTM_MODE_UNSUPPORTED);
        return FALSE;
    }

    if (btm_find_dev(bd_addr) == NULL) {
        BTM_TRACE_ERROR ("%s no device record for bd_addr=" MACSTR, __func__, MAC2STR(bd_addr));
        (*p_callback) (bd_addr, BT_TRANSPORT_LE, p_ref_data, BTM_UNKNOWN_ADDR);
        return FALSE;
    }

    tBTM_SEC_ACTION sec_act = btm_ble_determine_security_act(is_originator,
                                  bd_addr, p_serv_rec->security_flags);

    tBTM_BLE_SEC_ACT ble_sec_act = BTM_BLE_SEC_NONE;
    BOOLEAN status = FALSE;

    switch (sec_act)
    {
        case BTM_SEC_OK:
            BTM_TRACE_DEBUG ("%s Security met", __func__);
            p_callback(bd_addr, BT_TRANSPORT_LE, p_ref_data, BTM_SUCCESS);
            status = TRUE;
            break;

        case BTM_SEC_ENCRYPT:
            BTM_TRACE_DEBUG ("%s Encryption needs to be done", __func__);
            ble_sec_act = BTM_BLE_SEC_ENCRYPT;
            break;

        case BTM_SEC_ENCRYPT_MITM:
            BTM_TRACE_DEBUG ("%s Pairing with MITM needs to be done", __func__);
            ble_sec_act = BTM_BLE_SEC_ENCRYPT_MITM;
            break;

        case BTM_SEC_ENCRYPT_NO_MITM:
            BTM_TRACE_DEBUG ("%s Pairing with No MITM needs to be done", __func__);
            ble_sec_act = BTM_BLE_SEC_ENCRYPT_NO_MITM;
            break;

        case BTM_SEC_ENC_PENDING:
            BTM_TRACE_DEBUG ("%s Ecryption pending", __func__);
            break;
    }

    if (ble_sec_act == BTM_BLE_SEC_NONE) {
        return status;
    }

    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bd_addr, BT_TRANSPORT_LE);
    p_lcb->sec_act = sec_act;
    BTM_SetEncryption(bd_addr, BT_TRANSPORT_LE, p_callback, p_ref_data);

    return FALSE;
}


/*******************************************************************************
**
** Function         btm_ble_rand_enc_complete
**
** Description      This function is the callback functions for HCI_Rand command
**                  and HCI_Encrypt command is completed.
**                  This message is received from the HCI.
**
** Returns          void
**
*******************************************************************************/
void btm_ble_rand_enc_complete (UINT8 *p, UINT16 evt_len, UINT16 op_code, tBTM_RAND_ENC_CB *p_enc_cplt_cback)
{
    tBTM_RAND_ENC   params;
    UINT8           *p_dest = params.param_buf;
    UINT16          min_len = 1;

    BTM_TRACE_DEBUG ("btm_ble_rand_enc_complete");

    memset(&params, 0, sizeof(tBTM_RAND_ENC));

    if (!p_enc_cplt_cback || !p) {
        return;
    }

    if (op_code == HCI_BLE_RAND) {
        min_len = 1 + BT_OCTET8_LEN;
    } else if (op_code == HCI_BLE_ENCRYPT) {
        min_len = 1 + BT_OCTET16_LEN;
    }

    if (!btm_ble_hci_evt_has_len("rand_enc_cmpl", evt_len, min_len)) {
        params.status = HCI_ERR_UNSPECIFIED;
        (*p_enc_cplt_cback)(&params);
        return;
    }

    /* Pass parameters to the callback function */
    STREAM_TO_UINT8(params.status, p); /* command status */

    if (params.status == HCI_SUCCESS) {
        params.opcode = op_code;

        if (op_code == HCI_BLE_RAND) {
            params.param_len = BT_OCTET8_LEN;
        } else {
            params.param_len = BT_OCTET16_LEN;
        }

        memcpy(p_dest, p, params.param_len);  /* Fetch return info from HCI event message */
    }
    (*p_enc_cplt_cback)(&params);
}
#endif  ///SMP_INCLUDED == TRUE


/*******************************************************************************
**
** Function         btm_ble_get_enc_key_type
**
** Description      This function is to increment local sign counter
** Returns         None
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
void btm_ble_increment_sign_ctr(BD_ADDR bd_addr, BOOLEAN is_local )
{
    tBTM_SEC_DEV_REC *p_dev_rec;

    BTM_TRACE_DEBUG ("btm_ble_increment_sign_ctr is_local=%d", is_local);

    if ((p_dev_rec = btm_find_dev (bd_addr)) != NULL) {
        if (is_local) {
            p_dev_rec->ble.keys.local_counter++;
        } else {
            p_dev_rec->ble.keys.counter++;
        }
        BTM_TRACE_DEBUG ("is_local=%d local sign counter=%d peer sign counter=%d",
                         is_local,
                         p_dev_rec->ble.keys.local_counter,
                         p_dev_rec->ble.keys.counter);
    }
}
#endif  ///SMP_INCLUDED == TRUE
#endif  ///BLE_INCLUDED == TRUE

/*******************************************************************************
**
** Function         btm_ble_get_enc_key_type
**
** Description      This function is to get the BLE key type that has been exchanged
**                  in between local device and peer device.
**
** Returns          p_key_type: output parameter to carry the key type value.
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
#if (BLE_INCLUDED == TRUE)
BOOLEAN btm_ble_get_enc_key_type(BD_ADDR bd_addr, UINT8 *p_key_types)
{
    tBTM_SEC_DEV_REC *p_dev_rec;

    BTM_TRACE_DEBUG ("btm_ble_get_enc_key_type");

    if ((p_dev_rec = btm_find_dev (bd_addr)) != NULL) {
        *p_key_types = p_dev_rec->ble.key_type;
        return TRUE;
    }

    return FALSE;
}

/*******************************************************************************
**
** Function         btm_get_local_div
**
** Description      This function is called to read the local DIV
**
** Returns          TRUE - if a valid DIV is available
*******************************************************************************/
BOOLEAN btm_get_local_div (BD_ADDR bd_addr, UINT16 *p_div)
{
    tBTM_SEC_DEV_REC   *p_dev_rec;
    BOOLEAN            status = FALSE;
    BTM_TRACE_DEBUG ("btm_get_local_div");

    BTM_TRACE_DEBUG("bd_addr:%02x-%02x-%02x-%02x-%02x-%02x",
                    bd_addr[0], bd_addr[1],
                    bd_addr[2], bd_addr[3],
                    bd_addr[4], bd_addr[5]);

    *p_div = 0;
    p_dev_rec = btm_find_dev (bd_addr);

    if (p_dev_rec && p_dev_rec->ble.keys.div) {
        status = TRUE;
        *p_div = p_dev_rec->ble.keys.div;
    }
    BTM_TRACE_DEBUG ("btm_get_local_div status=%d (1-OK) DIV=0x%x", status, *p_div);
    return status;
}

/*******************************************************************************
**
** Function         btm_sec_save_le_key
**
** Description      This function is called by the SMP to update
**                  an  BLE key.  SMP is internal, whereas all the keys shall
**                  be sent to the application.  The function is also called
**                  when application passes ble key stored in NVRAM to the btm_sec.
**                  pass_to_application parameter is false in this case.
**
** Returns          void
**
*******************************************************************************/
void btm_sec_save_le_key(BD_ADDR bd_addr, tBTM_LE_KEY_TYPE key_type, tBTM_LE_KEY_VALUE *p_keys,
                         BOOLEAN pass_to_application)
{
    tBTM_SEC_DEV_REC *p_rec;
    tBTM_LE_EVT_DATA    cb_data;
    UINT8 i;

    BTM_TRACE_DEBUG ("btm_sec_save_le_key key_type=0x%x pass_to_application=%d", key_type, pass_to_application);
    /* Store the updated key in the device database */

    BTM_TRACE_DEBUG("bd_addr:%02x-%02x-%02x-%02x-%02x-%02x",
                    bd_addr[0], bd_addr[1],
                    bd_addr[2], bd_addr[3],
                    bd_addr[4], bd_addr[5]);

    if ((p_rec = btm_find_dev (bd_addr)) != NULL && (p_keys || key_type == BTM_LE_KEY_LID)) {
        btm_ble_init_pseudo_addr (p_rec, bd_addr, p_rec->ble.ble_addr_type);

        switch (key_type) {
        case BTM_LE_KEY_PENC:
            memcpy(p_rec->ble.keys.pltk, p_keys->penc_key.ltk, BT_OCTET16_LEN);
            memcpy(p_rec->ble.keys.rand, p_keys->penc_key.rand, BT_OCTET8_LEN);
            p_rec->ble.keys.sec_level = p_keys->penc_key.sec_level;
            p_rec->ble.keys.ediv = p_keys->penc_key.ediv;
            p_rec->ble.keys.key_size = p_keys->penc_key.key_size;
            p_rec->ble.key_type |= BTM_LE_KEY_PENC;
            p_rec->sec_flags |= BTM_SEC_LE_LINK_KEY_KNOWN;
            if (p_keys->penc_key.sec_level == SMP_SEC_AUTHENTICATED) {
                p_rec->sec_flags |= BTM_SEC_LE_LINK_KEY_AUTHED;
            } else {
                p_rec->sec_flags &= ~(BTM_SEC_LE_LINK_KEY_AUTHED | BTM_SEC_LE_AUTHENTICATED);
            }
            BTM_TRACE_DEBUG("BTM_LE_KEY_PENC key_type=0x%x sec_flags=0x%x sec_leve=0x%x",
                            p_rec->ble.key_type,
                            p_rec->sec_flags,
                            p_rec->ble.keys.sec_level);
            break;

        case BTM_LE_KEY_PID:
            for (i = 0; i < BT_OCTET16_LEN; i++) {
                p_rec->ble.keys.irk[i] = p_keys->pid_key.irk[i];
            }

            //memcpy( p_rec->ble.keys.irk, p_keys->pid_key, BT_OCTET16_LEN); todo will crash the system
            memcpy(p_rec->ble.static_addr, p_keys->pid_key.static_addr, BD_ADDR_LEN);
            p_rec->ble.static_addr_type = p_keys->pid_key.addr_type;
            p_rec->ble.key_type |= BTM_LE_KEY_PID;
            BTM_TRACE_DEBUG("BTM_LE_KEY_PID key_type=0x%x save peer IRK",  p_rec->ble.key_type);
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
            /* A pseudo bond record must NEVER be consolidated onto the peer
             * Identity, otherwise two local identities of the same phone (which
             * share the peer IRK / static_addr) collapse into a single device
             * record and overwrite each other's LTK. Detect it two ways:
             *   1) an active dual-identity link: the side table has this handle;
             *   2) an NVS-loaded bond marked as pseudo: BTA_DmAddBleDevice queued
             *      is_pseudo_bond=TRUE and bta_dm_add_ble_device called
             *      BTM_BleMarkPseudoBond() before this PID was added. This is the
             *      authoritative signal (no live connection exists at boot). */
            if (!btm_ble_conn_identity_exists_by_handle(p_rec->ble_hci_handle) &&
                !p_rec->ble.is_pseudo_bond)
#endif
            {
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
                BLE_PSEUDO_DBG("PID: handle=0x%x NOT a pseudo bond -> overwrite bd_addr + consolidate (default)",
                               p_rec->ble_hci_handle);
#endif
                /* update device record address as static address */
                memcpy(p_rec->bd_addr, p_keys->pid_key.static_addr, BD_ADDR_LEN);
                /* combine DUMO device security record if needed */
                btm_consolidate_dev(p_rec);
            }
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE && BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
            else {
                BLE_PSEUDO_DBG("PID: handle=0x%x IS a pseudo bond -> keep bd_addr=" BLE_PSEUDO_BDA_FMT
                               ", skip consolidate (LTK isolated)",
                               p_rec->ble_hci_handle, BLE_PSEUDO_BDA(p_rec->bd_addr));
            }
#endif
            break;

        case BTM_LE_KEY_PCSRK:
            memcpy(p_rec->ble.keys.pcsrk, p_keys->pcsrk_key.csrk, BT_OCTET16_LEN);
            p_rec->ble.keys.srk_sec_level = p_keys->pcsrk_key.sec_level;
            p_rec->ble.keys.counter  = p_keys->pcsrk_key.counter;
            p_rec->ble.key_type |= BTM_LE_KEY_PCSRK;
            p_rec->sec_flags |=  BTM_SEC_LE_LINK_KEY_KNOWN;
            if ( p_keys->pcsrk_key.sec_level == SMP_SEC_AUTHENTICATED) {
                p_rec->sec_flags |= BTM_SEC_LE_LINK_KEY_AUTHED;
            } else {
                p_rec->sec_flags &= ~(BTM_SEC_LE_LINK_KEY_AUTHED | BTM_SEC_LE_AUTHENTICATED);
            }

            BTM_TRACE_DEBUG("BTM_LE_KEY_PCSRK key_type=0x%x sec_flags=0x%x sec_level=0x%x peer_counter=%d",
                            p_rec->ble.key_type,
                            p_rec->sec_flags,
                            p_rec->ble.keys.srk_sec_level,
                            p_rec->ble.keys.counter );
            break;

        case BTM_LE_KEY_LENC:
            memcpy(p_rec->ble.keys.lltk, p_keys->lenc_key.ltk, BT_OCTET16_LEN);
            p_rec->ble.keys.div = p_keys->lenc_key.div; /* update DIV */
            p_rec->ble.keys.sec_level = p_keys->lenc_key.sec_level;
            p_rec->ble.keys.key_size = p_keys->lenc_key.key_size;
            p_rec->ble.key_type |= BTM_LE_KEY_LENC;

            /* Set that link key is known since this shares field with BTM_SEC_FLAG_LKEY_KNOWN flag in stack/btm_api.h*/
            p_rec->sec_flags |=  BTM_SEC_LE_LINK_KEY_KNOWN;
            if ( p_keys->lenc_key.sec_level == SMP_SEC_AUTHENTICATED) {
                p_rec->sec_flags |= BTM_SEC_LE_LINK_KEY_AUTHED;
            } else {
                p_rec->sec_flags &= ~(BTM_SEC_LE_LINK_KEY_AUTHED | BTM_SEC_LE_AUTHENTICATED);
            }

            BTM_TRACE_DEBUG("BTM_LE_KEY_LENC key_type=0x%x DIV=0x%x key_size=0x%x sec_level=0x%x",
                            p_rec->ble.key_type,
                            p_rec->ble.keys.div,
                            p_rec->ble.keys.key_size,
                            p_rec->ble.keys.sec_level );
            break;

        case BTM_LE_KEY_LCSRK:/* local CSRK has been delivered */
            memcpy (p_rec->ble.keys.lcsrk, p_keys->lcsrk_key.csrk, BT_OCTET16_LEN);
            p_rec->ble.keys.div = p_keys->lcsrk_key.div; /* update DIV */
            p_rec->ble.keys.local_csrk_sec_level = p_keys->lcsrk_key.sec_level;
            p_rec->ble.keys.local_counter  = p_keys->lcsrk_key.counter;
            p_rec->ble.key_type |= BTM_LE_KEY_LCSRK;
            BTM_TRACE_DEBUG("BTM_LE_KEY_LCSRK key_type=0x%x DIV=0x%x scrk_sec_level=0x%x local_counter=%d",
                            p_rec->ble.key_type,
                            p_rec->ble.keys.div,
                            p_rec->ble.keys.local_csrk_sec_level,
                            p_rec->ble.keys.local_counter );
            break;

        case BTM_LE_KEY_LID:
            p_rec->ble.key_type |= BTM_LE_KEY_LID;
            break;
        default:
            BTM_TRACE_WARNING("btm_sec_save_le_key (Bad key_type 0x%02x)", key_type);
            return;
        }

        BTM_TRACE_DEBUG ("BLE key type 0x%02x updated for BDA: %08x%04x (btm_sec_save_le_key)", key_type,
                         (bd_addr[0] << 24) + (bd_addr[1] << 16) + (bd_addr[2] << 8) + bd_addr[3],
                         (bd_addr[4] << 8) + bd_addr[5]);

        /* Notify the application that one of the BLE keys has been updated
           If link key is in progress, it will get sent later.*/
        if (pass_to_application && btm_cb.api.p_le_callback) {
            cb_data.key.p_key_value = p_keys;
            cb_data.key.key_type = key_type;

            (*btm_cb.api.p_le_callback) (BTM_LE_KEY_EVT, bd_addr, &cb_data);
        }
        return;
    }

    BTM_TRACE_WARNING ("BLE key type 0x%02x called for Unknown BDA or type: %08x%04x !! (btm_sec_save_le_key)", key_type,
                       (bd_addr[0] << 24) + (bd_addr[1] << 16) + (bd_addr[2] << 8) + bd_addr[3],
                       (bd_addr[4] << 8) + bd_addr[5]);

    if (p_rec) {
        BTM_TRACE_DEBUG ("sec_flags=0x%x", p_rec->sec_flags);
    }
}

/*******************************************************************************
**
** Function         btm_ble_update_sec_key_size
**
** Description      update the current lin kencryption key size
**
** Returns          void
**
*******************************************************************************/
void btm_ble_update_sec_key_size(BD_ADDR bd_addr, UINT8 enc_key_size)
{
    tBTM_SEC_DEV_REC *p_rec;

    BTM_TRACE_DEBUG("btm_ble_update_sec_key_size enc_key_size = %d", enc_key_size);

    if ((p_rec = btm_find_dev (bd_addr)) != NULL ) {
        p_rec->enc_key_size = enc_key_size;
    }
}


/*******************************************************************************
**
** Function         btm_ble_read_sec_key_size
**
** Description      update the current lin kencryption key size
**
** Returns          void
**
*******************************************************************************/
UINT8 btm_ble_read_sec_key_size(BD_ADDR bd_addr)
{
    tBTM_SEC_DEV_REC *p_rec;

    if ((p_rec = btm_find_dev (bd_addr)) != NULL ) {
        return p_rec->enc_key_size;
    } else {
        return 0;
    }
    return 0;
}

/*******************************************************************************
**
** Function         btm_ble_link_sec_check
**
** Description      Check BLE link security level match.
**
** Returns          TRUE: check is OK and the *p_sec_req_act contain the action
**
*******************************************************************************/
void btm_ble_link_sec_check(BD_ADDR bd_addr, tBTM_LE_AUTH_REQ auth_req, tBTM_BLE_SEC_REQ_ACT *p_sec_req_act)
{
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev (bd_addr);
    UINT8 req_sec_level = BTM_LE_SEC_NONE, cur_sec_level = BTM_LE_SEC_NONE;

    BTM_TRACE_DEBUG ("btm_ble_link_sec_check auth_req =0x%x", auth_req);

    if (p_dev_rec == NULL) {
        BTM_TRACE_ERROR ("btm_ble_link_sec_check received for unknown device");
        *p_sec_req_act = BTM_BLE_SEC_REQ_ACT_NONE;
        return;
    }

    if (p_dev_rec->sec_state == BTM_SEC_STATE_ENCRYPTING ||
            p_dev_rec->sec_state == BTM_SEC_STATE_AUTHENTICATING) {
        /* race condition: discard the security request while master is encrypting the link */
        *p_sec_req_act = BTM_BLE_SEC_REQ_ACT_DISCARD;
    } else {
        req_sec_level = BTM_LE_SEC_UNAUTHENTICATE;
        if (auth_req & BTM_LE_AUTH_REQ_MITM) {
            req_sec_level = BTM_LE_SEC_AUTHENTICATED;
        }

        BTM_TRACE_DEBUG ("dev_rec sec_flags=0x%x", p_dev_rec->sec_flags);

        /* currently encrypted  */
        if (p_dev_rec->sec_flags & BTM_SEC_LE_ENCRYPTED) {
            if (p_dev_rec->sec_flags & BTM_SEC_LE_AUTHENTICATED) {
                cur_sec_level = BTM_LE_SEC_AUTHENTICATED;
            } else {
                cur_sec_level = BTM_LE_SEC_UNAUTHENTICATE;
            }
        } else { /* unencrypted link */
            /* if bonded, get the key security level */
            if (p_dev_rec->ble.key_type & BTM_LE_KEY_PENC) {
                cur_sec_level = p_dev_rec->ble.keys.sec_level;
            } else {
                cur_sec_level = BTM_LE_SEC_NONE;
            }
        }

        if (cur_sec_level >= req_sec_level) {
            /* To avoid re-encryption on an encrypted link for an equal condition encryption */
            *p_sec_req_act = BTM_BLE_SEC_REQ_ACT_ENCRYPT;
        } else {
            *p_sec_req_act = BTM_BLE_SEC_REQ_ACT_PAIR; /* start the pariring process to upgrade the keys*/
        }
    }

    BTM_TRACE_DEBUG("cur_sec_level=%d req_sec_level=%d sec_req_act=%d",
                    cur_sec_level,
                    req_sec_level,
                    *p_sec_req_act);


}
#endif  ///BLE_INCLUDED == TRUE
#endif  ///SMP_INCLUDED == TRUE

#if (BLE_INCLUDED == TRUE)
/*******************************************************************************
**
** Function         btm_ble_set_encryption
**
** Description      This function is called to ensure that LE connection is
**                  encrypted.  Should be called only on an open connection.
**                  Typically only needed for connections that first want to
**                  bring up unencrypted links, then later encrypt them.
**
** Returns          void
**                  the local device ER is copied into er
**
*******************************************************************************/
tBTM_STATUS btm_ble_set_encryption (BD_ADDR bd_addr, void *p_ref_data, UINT8 link_role)
{
    tBTM_STATUS         cmd = BTM_NO_RESOURCES;
#if (SMP_INCLUDED == TRUE)
    tBTM_BLE_SEC_ACT    sec_act = *(tBTM_BLE_SEC_ACT *)p_ref_data ;
    tBTM_SEC_DEV_REC    *p_rec = btm_find_dev (bd_addr);
    tBTM_BLE_SEC_REQ_ACT sec_req_act;
    tBTM_LE_AUTH_REQ    auth_req;

    if (p_rec == NULL) {
        BTM_TRACE_WARNING ("btm_ble_set_encryption (NULL device record!! sec_act=0x%x", sec_act);
        return (BTM_WRONG_MODE);
    }

    BTM_TRACE_DEBUG ("btm_ble_set_encryption sec_act=0x%x role_master=%d", sec_act, p_rec->role_master);

    if (sec_act == BTM_BLE_SEC_ENCRYPT_MITM) {
        p_rec->security_required |= BTM_SEC_IN_MITM;
    }

    switch (sec_act) {
    case BTM_BLE_SEC_ENCRYPT:
        if (link_role == BTM_ROLE_MASTER && (p_rec->ble.key_type & BTM_LE_KEY_PENC)) {
            /* start link layer encryption using the security info stored */
            cmd = btm_ble_start_encrypt(bd_addr, FALSE, NULL);
            break;
        }
    /* if salve role then fall through to call SMP_Pair below which will send a
       sec_request to request the master to encrypt the link */
    case BTM_BLE_SEC_ENCRYPT_NO_MITM:
    case BTM_BLE_SEC_ENCRYPT_MITM:
        if ((link_role == BTM_ROLE_MASTER) && (sec_act != BTM_BLE_SEC_ENCRYPT)) {
            auth_req = (sec_act == BTM_BLE_SEC_ENCRYPT_NO_MITM)
                       ? SMP_AUTH_GEN_BOND : (SMP_AUTH_GEN_BOND | SMP_AUTH_YN_BIT);
            btm_ble_link_sec_check (bd_addr, auth_req, &sec_req_act);

            if (sec_req_act == BTM_BLE_SEC_REQ_ACT_ENCRYPT) {
                cmd = btm_ble_start_encrypt(bd_addr, FALSE, NULL);
                break;
            }
        }
#if (SMP_SLAVE_CON_PARAMS_UPD_ENABLE == TRUE)
        // already have encrypted information, do not need to update connection parameters
        if(link_role == BTM_ROLE_SLAVE && (p_rec->ble.key_type & BTM_LE_KEY_PENC)) {
            p_rec->ble.skip_update_conn_param = true;
        } else {
            p_rec->ble.skip_update_conn_param = false;
        }
#endif
        if (SMP_Pair(bd_addr) == SMP_STARTED) {
            cmd = BTM_CMD_STARTED;
            p_rec->sec_state = BTM_SEC_STATE_AUTHENTICATING;
        }
        break;

    default:
        cmd = BTM_WRONG_MODE;
        break;
    }
#endif  ///SMP_INCLUDED == TRUE
    return cmd;
}

/*******************************************************************************
**
** Function         btm_ble_ltk_request
**
** Description      This function is called when encryption request is received
**                  on a slave device.
**
**
** Returns          void
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
void btm_ble_ltk_request(UINT16 handle, UINT8 rand[8], UINT16 ediv)
{
    tBTM_CB *p_cb = &btm_cb;
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev_by_handle (handle);
    BT_OCTET16 dummy_stk = {0};

    BTM_TRACE_DEBUG ("btm_ble_ltk_request");

    p_cb->ediv = ediv;

    memcpy(p_cb->enc_rand, rand, BT_OCTET8_LEN);

    if (p_dev_rec != NULL) {
        if (!smp_proc_ltk_request(p_dev_rec->bd_addr)) {
            btm_ble_ltk_request_reply(p_dev_rec->bd_addr, FALSE, dummy_stk);
        }
    }

}
#endif  ///SMP_INCLUDED == TRUE


/*******************************************************************************
**
** Function         btm_ble_start_encrypt
**
** Description      This function is called to start LE encryption.
**
**
** Returns          BTM_SUCCESS if encryption was started successfully
**
*******************************************************************************/
tBTM_STATUS btm_ble_start_encrypt(BD_ADDR bda, BOOLEAN use_stk, BT_OCTET16 stk)
{
#if (SMP_INCLUDED == TRUE)
    tBTM_CB *p_cb = &btm_cb;
    tBTM_SEC_DEV_REC    *p_rec = btm_find_dev (bda);
    BT_OCTET8    dummy_rand = {0};
#endif  ///SMP_INCLUDED == TRUE

    tBTM_STATUS  rt = BTM_NO_RESOURCES;
#if (SMP_INCLUDED == TRUE)
    BTM_TRACE_DEBUG ("btm_ble_start_encrypt");

    if (!p_rec ) {
        BTM_TRACE_ERROR("Link is not active, can not encrypt!");
        return BTM_WRONG_MODE;
    }

    if (p_rec->sec_state == BTM_SEC_STATE_ENCRYPTING) {
        BTM_TRACE_WARNING("Link Encryption is active, Busy!");
        return BTM_BUSY;
    }

    p_cb->enc_handle = p_rec->ble_hci_handle;

    if (use_stk) {
        if (btsnd_hcic_ble_start_enc(p_rec->ble_hci_handle, dummy_rand, 0, stk)) {
            rt = BTM_CMD_STARTED;
        }
    } else if (p_rec->ble.key_type & BTM_LE_KEY_PENC) {
        if (btsnd_hcic_ble_start_enc(p_rec->ble_hci_handle, p_rec->ble.keys.rand,
                                     p_rec->ble.keys.ediv, p_rec->ble.keys.pltk)) {
            rt = BTM_CMD_STARTED;
        }
    } else {
        BTM_TRACE_ERROR("No key available to encrypt the link");
    }
    if (rt == BTM_CMD_STARTED) {
        if (p_rec->sec_state == BTM_SEC_STATE_IDLE) {
            p_rec->sec_state = BTM_SEC_STATE_ENCRYPTING;
        }
    }
#endif  ///SMP_INCLUDED == TRUE
    return rt;
}

/*******************************************************************************
**
** Function         btm_ble_link_encrypted
**
** Description      This function is called when LE link encryption status is changed.
**
** Returns          void
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
void btm_ble_link_encrypted(BD_ADDR bd_addr, UINT8 encr_enable)
{
#if BLE_INCLUDED == TRUE
    l2cble_notify_le_connection(bd_addr);
#endif // BLE_INCLUDED == TRUE
    tBTM_SEC_DEV_REC    *p_dev_rec = btm_find_dev (bd_addr);
    BOOLEAN             enc_cback;

    if (!p_dev_rec) {
        BTM_TRACE_WARNING ("btm_ble_link_encrypted (No Device Found!) encr_enable=%d", encr_enable);
        return;
    }

    BTM_TRACE_DEBUG ("btm_ble_link_encrypted encr_enable=%d", encr_enable);

    enc_cback = (p_dev_rec->sec_state == BTM_SEC_STATE_ENCRYPTING);

    smp_link_encrypted(bd_addr, encr_enable);

    BTM_TRACE_DEBUG(" p_dev_rec->sec_flags=0x%x", p_dev_rec->sec_flags);

    if (encr_enable && p_dev_rec->enc_key_size == 0) {
        p_dev_rec->enc_key_size = p_dev_rec->ble.keys.key_size;
    }

    p_dev_rec->sec_state = BTM_SEC_STATE_IDLE;
    if (p_dev_rec->p_callback && enc_cback) {
        if (encr_enable) {
            btm_sec_dev_rec_cback_event(p_dev_rec, BTM_SUCCESS, TRUE);
        } else if (p_dev_rec->role_master) {
            btm_sec_dev_rec_cback_event(p_dev_rec, BTM_ERR_PROCESSING, TRUE);
        }

    }
    /* to notify GATT to send data if any request is pending */
    gatt_notify_enc_cmpl(p_dev_rec->ble.pseudo_addr);
}
#endif  ///SMP_INCLUDED == TRUE


/*******************************************************************************
**
** Function         btm_ble_ltk_request_reply
**
** Description      This function is called to send a LTK request reply on a slave
**                  device.
**
** Returns          void
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
void btm_ble_ltk_request_reply(BD_ADDR bda,  BOOLEAN use_stk, BT_OCTET16 stk)
{
    tBTM_SEC_DEV_REC    *p_rec = btm_find_dev (bda);
    tBTM_CB *p_cb = &btm_cb;

    if (p_rec == NULL) {
        BTM_TRACE_ERROR("%s received for unknown device "MACSTR"", __func__, MAC2STR(bda));
        return;
    }

    BTM_TRACE_DEBUG ("%s key_type=%x key_size=%d", __func__, p_rec->ble.key_type, p_rec->ble.keys.key_size);
    p_cb->enc_handle = p_rec->ble_hci_handle;
    p_cb->key_size = p_rec->ble.keys.key_size;

    if (use_stk) {
        btsnd_hcic_ble_ltk_req_reply(btm_cb.enc_handle, stk);
    } else { /* calculate LTK using peer device  */
        if (p_rec->ble.key_type & BTM_LE_KEY_LENC) {
            btsnd_hcic_ble_ltk_req_reply(btm_cb.enc_handle, p_rec->ble.keys.lltk);
        } else {
            btsnd_hcic_ble_ltk_req_neg_reply(btm_cb.enc_handle);
        }
    }
}

/*******************************************************************************
**
** Function         btm_ble_io_capabilities_req
**
** Description      This function is called to handle SMP get IO capability request.
**
** Returns          void
**
*******************************************************************************/
UINT8 btm_ble_io_capabilities_req(tBTM_SEC_DEV_REC *p_dev_rec, tBTM_LE_IO_REQ *p_data)
{
    UINT8           callback_rc = BTM_SUCCESS;
    BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req");
    if (btm_cb.api.p_le_callback) {
        /* the callback function implementation may change the IO capability... */
        callback_rc = (*btm_cb.api.p_le_callback) (BTM_LE_IO_REQ_EVT, p_dev_rec->bd_addr, (tBTM_LE_EVT_DATA *)p_data);
    }
#if BTM_OOB_INCLUDED == TRUE
    if ((callback_rc == BTM_SUCCESS) || (BTM_OOB_UNKNOWN != p_data->oob_data))
#else
    if (callback_rc == BTM_SUCCESS)
#endif
    {
#if BTM_BLE_CONFORMANCE_TESTING == TRUE
        if (btm_cb.devcb.keep_rfu_in_auth_req) {
            BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req keep_rfu_in_auth_req = %u",
                             btm_cb.devcb.keep_rfu_in_auth_req);
            p_data->auth_req &= BTM_LE_AUTH_REQ_MASK_KEEP_RFU;
            btm_cb.devcb.keep_rfu_in_auth_req = FALSE;
        } else {
            /* default */
            p_data->auth_req &= BTM_LE_AUTH_REQ_MASK;
        }
#else
        p_data->auth_req &= BTM_LE_AUTH_REQ_MASK;
#endif

        BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req 1: p_dev_rec->security_required = %d auth_req:%d",
                         p_dev_rec->security_required, p_data->auth_req);
        BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req 2: i_keys=0x%x r_keys=0x%x (bit 0-LTK 1-IRK 2-CSRK)",
                         p_data->init_keys,
                         p_data->resp_keys);

        /* if authentication requires MITM protection, put on the mask */
        if (p_dev_rec->security_required & BTM_SEC_IN_MITM) {
            p_data->auth_req |= BTM_LE_AUTH_REQ_MITM;
        }

        if (!(p_data->auth_req & SMP_AUTH_BOND)) {
            BTM_TRACE_DEBUG("Non bonding: No keys should be exchanged");
            p_data->init_keys = 0;
            p_data->resp_keys = 0;
        }

        BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req 3: auth_req:%d\n", p_data->auth_req);
        BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req 4: i_keys=0x%x r_keys=0x%x\n",
                         p_data->init_keys,
                         p_data->resp_keys);

        BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req 5: p_data->io_cap = %d auth_req:%d\n",
                         p_data->io_cap, p_data->auth_req);

        /* remove MITM protection requirement if IO cap does not allow it */
        if ((p_data->io_cap == BTM_IO_CAP_NONE) && p_data->oob_data == SMP_OOB_NONE) {
            p_data->auth_req &= ~BTM_LE_AUTH_REQ_MITM;
        }

        if (!(p_data->auth_req & SMP_SC_SUPPORT_BIT)) {
            /* if Secure Connections are not supported then remove LK derivation,
            ** and keypress notifications.
            */
            BTM_TRACE_DEBUG("%s-SC not supported -> No LK derivation, no keypress notifications",
                            __func__);
            p_data->auth_req &= ~SMP_KP_SUPPORT_BIT;
            p_data->init_keys &= ~SMP_SEC_KEY_TYPE_LK;
            p_data->resp_keys &= ~SMP_SEC_KEY_TYPE_LK;
        }

        BTM_TRACE_DEBUG ("btm_ble_io_capabilities_req 6: IO_CAP:%d oob_data:%d auth_req:0x%02x\n",
                         p_data->io_cap, p_data->oob_data, p_data->auth_req);
    }
    return callback_rc;
}
#endif  ///SMP_INCLUDED == TRUE


/*******************************************************************************
**
** Function         btm_ble_br_keys_req
**
** Description      This function is called to handle SMP request for keys sent
**                  over BR/EDR.
**
** Returns          void
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
UINT8 btm_ble_br_keys_req(tBTM_SEC_DEV_REC *p_dev_rec, tBTM_LE_IO_REQ *p_data)
{
    UINT8           callback_rc = BTM_SUCCESS;
    BTM_TRACE_DEBUG ("%s\n", __func__);
    if (btm_cb.api.p_le_callback) {
        /* the callback function implementation may change the IO capability... */
        callback_rc = (*btm_cb.api.p_le_callback) (BTM_LE_IO_REQ_EVT, p_dev_rec->bd_addr,
                      (tBTM_LE_EVT_DATA *)p_data);
    }
    return callback_rc;
}
#endif  ///SMP_INCLUDED


#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE)
/*******************************************************************************
**
** Function         btm_ble_adjust_conn_addr_for_ext_adv
**
** Description      Rewrite p_acl->conn_addr / conn_addr_type from the
**                  per-set state in extend_adv_cb.inst[] for the ext-adv
**                  instance that produced this connection.
**
**                  The defaults written by btm_acl_created() and
**                  btm_ble_refresh_local_resolvable_private_addr() come
**                  from the global addr_mgnt_cb single slot, which in
**                  multi-ADV may not reflect the policy actually used on
**                  air for THIS connection and causes SMP c1 / f5 / f6
**                  to compute the wrong local address (pair fail 0x04).
**
**                  RPA paths (own_addr_type 0x02 or 0x03 with a valid
**                  local RPA in the LE Enhanced Connection Complete event)
**                  are left untouched. When the controller falls back to
**                  identity (zero local_rpa) the global private_addr written
**                  by btm_ble_refresh_local_resolvable_private_addr() is
**                  replaced: for 0x03 with the per-set static random, and for
**                  0x02 with the public identity address.
**
**                  No-op when no ext-adv instance matches the handle
**                  (initiator role or legacy adv).
**
** Returns          void
**
*******************************************************************************/
void btm_ble_adjust_conn_addr_for_ext_adv(UINT16 handle)
{
    UINT8 inst;
    tACL_CONN *p_acl;
    tBLE_ADDR_TYPE on_air_type;

    inst = BTM_BleGetExtAdvInstByConHandle(handle);
    if (inst >= MAX_BLE_ADV_INSTANCE) {
        return;
    }

    p_acl = btm_handle_to_acl(handle);
    if (p_acl == NULL) {
        BTM_TRACE_WARNING("%s: no ACL for handle 0x%04x, skip", __func__, handle);
        return;
    }

    on_air_type = extend_adv_cb.inst[inst].own_addr_type;
    if (on_air_type == BLE_ADDR_PUBLIC) {
        p_acl->conn_addr_type = BLE_ADDR_PUBLIC;
        memcpy(p_acl->conn_addr,
               controller_get_interface()->get_address()->address,
               BD_ADDR_LEN);
    } else if (on_air_type == BLE_ADDR_RANDOM &&
               extend_adv_cb.inst[inst].rand_addr_set) {
        p_acl->conn_addr_type = BLE_ADDR_RANDOM;
        memcpy(p_acl->conn_addr,
               extend_adv_cb.inst[inst].rand_addr,
               BD_ADDR_LEN);
    } else if (on_air_type == BLE_ADDR_RANDOM_ID &&
               extend_adv_cb.inst[inst].rand_addr_set &&
               !BTM_BLE_IS_RESOLVE_BDA(p_acl->conn_addr)) {
        /* Identity fallback: controller used per-set static random, not RPA. */
        p_acl->conn_addr_type = BLE_ADDR_RANDOM;
        memcpy(p_acl->conn_addr,
               extend_adv_cb.inst[inst].rand_addr,
               BD_ADDR_LEN);
    } else if (on_air_type == BLE_ADDR_PUBLIC_ID &&
               !BTM_BLE_IS_RESOLVE_BDA(p_acl->conn_addr)) {
        /* Identity fallback: controller used the public identity, not an RPA.
         * The RPA path (conn_addr already holds a valid local RPA) is left
         * untouched by the IS_RESOLVE_BDA guard, mirroring the 0x03 case. */
        p_acl->conn_addr_type = BLE_ADDR_PUBLIC;
        memcpy(p_acl->conn_addr,
               controller_get_interface()->get_address()->address,
               BD_ADDR_LEN);
    }

    BTM_TRACE_DEBUG("%s: handle=0x%04x inst=%u type=%u addr=%02x:%02x:%02x:%02x:%02x:%02x",
                    __func__, handle, inst, p_acl->conn_addr_type,
                    p_acl->conn_addr[0], p_acl->conn_addr[1], p_acl->conn_addr[2],
                    p_acl->conn_addr[3], p_acl->conn_addr[4], p_acl->conn_addr[5]);
}
#endif /* (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE) */

#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
/*******************************************************************************
** Function         btm_ble_pseudo_bringup_conn
**
** Description      Shared peripheral connection-completion path for the
**                  pseudo-address bond feature, used by both the synchronous
**                  btm_ble_conn_complete() branch and the asynchronous RPA
**                  resolution callback. It derives the Host pseudo from the
**                  (local, peer-identity) pair and brings the link up on that
**                  pseudo, or keeps the real peer (fallback_bda) when the local
**                  identity is not yet resolvable (deferred to adv-terminate).
**
**                  When air_peer is non-NULL the ACL active_remote_addr is
**                  restored to the real on-air RPA so SC pairing f5/f6 stays
**                  valid after host RPA resolution rewrote bda to the pseudo.
**
**                  The address actually used to index the ACL / device record
**                  is written to conn_index_bda_out. tag only labels the trace.
*******************************************************************************/
static void btm_ble_pseudo_bringup_conn(UINT16 handle, UINT8 role,
                                        const BD_ADDR hash_peer, UINT8 hash_peer_type,
                                        const BD_ADDR fallback_bda, UINT8 bda_type,
                                        UINT16 conn_interval, UINT16 conn_latency,
                                        UINT16 conn_timeout, BOOLEAN match,
                                        const UINT8 *air_peer, UINT8 air_peer_type,
                                        UINT8 pawr_adv_handle, UINT16 pawr_sync_handle,
                                        const char *tag, BD_ADDR conn_index_bda_out)
{
    BD_ADDR pseudo;

    if (role == HCI_ROLE_SLAVE &&
        btm_ble_make_conn_pseudo(handle, (UINT8 *)hash_peer, hash_peer_type, pseudo)) {
        memcpy(conn_index_bda_out, pseudo, BD_ADDR_LEN);
        BLE_PSEUDO_DBG("conn_complete[%s]: keyed handle=0x%x peer=" BLE_PSEUDO_BDA_FMT
                       " -> pseudo=" BLE_PSEUDO_BDA_FMT,
                       tag, handle, BLE_PSEUDO_BDA(hash_peer), BLE_PSEUDO_BDA(pseudo));
    } else {
        memcpy(conn_index_bda_out, fallback_bda, BD_ADDR_LEN);
        if (role == HCI_ROLE_SLAVE) {
            BLE_PSEUDO_DBG("conn_complete[%s]: local NOT ready, defer to adv-terminate; handle=0x%x peer="
                           BLE_PSEUDO_BDA_FMT, tag, handle, BLE_PSEUDO_BDA(fallback_bda));
        }
    }

    btm_ble_connected(conn_index_bda_out, handle, HCI_ENCRYPT_MODE_DISABLED, role, bda_type, match);
    l2cble_conn_comp(handle, role, conn_index_bda_out, bda_type, conn_interval,
                     conn_latency, conn_timeout, pawr_adv_handle, pawr_sync_handle);

    /* Host RPA resolution replaced the on-air RPA with a stored pseudo on the
     * ACL. Restore the real on-air peer address so SC pairing f5/f6 uses what
     * the peer actually put on air (otherwise the DHKey check fails on a
     * resolved reconnect). The pseudo stays the dev_rec index. */
    if (air_peer != NULL && role == HCI_ROLE_SLAVE) {
        tACL_CONN *p_air = btm_handle_to_acl(handle);
        if (p_air != NULL && BTM_BLE_IS_RESOLVE_BDA(air_peer)) {
            memcpy(p_air->active_remote_addr, air_peer, BD_ADDR_LEN);
            p_air->active_remote_addr_type = air_peer_type;
            BLE_PSEUDO_DBG("force air addr: handle=0x%x active_remote=" BLE_PSEUDO_BDA_FMT " type %u",
                           handle, BLE_PSEUDO_BDA(air_peer), air_peer_type);
        }
    }
}
#endif /* BLE_PERIPH_PSEUDO_ADDR_BOND */

#if (BLE_PRIVACY_SPT == TRUE )
/*******************************************************************************
**
** Function         btm_ble_resolve_random_addr_on_conn_cmpl
**
** Description      resolve random address complete on connection complete event.
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_resolve_random_addr_on_conn_cmpl(void *p_rec, void *p_data)
{
    UINT8   *p = (UINT8 *)p_data;
    tBTM_SEC_DEV_REC    *match_rec = (tBTM_SEC_DEV_REC *) p_rec;
    UINT8       role, bda_type;
    UINT16      handle;
    BD_ADDR     bda, local_rpa, peer_rpa;
    UINT16      conn_interval, conn_latency, conn_timeout;
    UINT8       pawr_adv_handle;
    UINT16      pawr_sync_handle;
    BOOLEAN     match = FALSE;
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
    BD_ADDR     air_peer;       /* on-air peer address (RPA) before resolution rewrite */
    UINT8       air_peer_type;
#endif

    ++p;
    STREAM_TO_UINT16   (handle, p);
    STREAM_TO_UINT8    (role, p);
    STREAM_TO_UINT8    (bda_type, p);
    STREAM_TO_BDADDR   (bda, p);
    // if the enhanced is true, means the connection is enhanced connect,
    // so the packet should include the local Resolvable Private Address and Peer Resolvable Private Address
    if (s_conn_enhanced) {
        STREAM_TO_BDADDR(local_rpa, p);
        STREAM_TO_BDADDR(peer_rpa, p);
    }
    STREAM_TO_UINT16   (conn_interval, p);
    STREAM_TO_UINT16   (conn_latency, p);
    STREAM_TO_UINT16   (conn_timeout, p);
    pawr_adv_handle = s_conn_pawr_adv_handle;
    pawr_sync_handle = s_conn_pawr_sync_handle;

    handle = HCID_GET_HANDLE (handle);
    BTM_TRACE_EVENT ("%s\n", __func__);

#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
    /* Snapshot the real on-air peer address (the RPA the controller reported)
     * BEFORE host RPA resolution rewrites bda to a stored pseudo_addr. SC
     * pairing f5/f6 must use this real on-air address, not the pseudo. */
    memcpy(air_peer, bda, BD_ADDR_LEN);
    air_peer_type = bda_type;
#endif

    if (match_rec) {
        BTM_TRACE_DEBUG("%s matched and resolved random address", __func__);
        match = TRUE;
        match_rec->ble.active_addr_type = BTM_BLE_ADDR_RRA;
        memcpy(match_rec->ble.cur_rand_addr, bda, BD_ADDR_LEN);
        if (!btm_ble_init_pseudo_addr (match_rec, bda, BLE_ADDR_RANDOM)) {
            /* assign the original address to be the current report address */
            memcpy(bda, match_rec->ble.pseudo_addr, BD_ADDR_LEN);
        } else {
            memcpy(bda, match_rec->bd_addr, BD_ADDR_LEN);
        }
    } else {
        BTM_TRACE_DEBUG("%s unable to match and resolve random address", __func__);
    }

#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
    {
        BD_ADDR conn_bda;
        BD_ADDR hash_peer;
        UINT8   hash_peer_type = air_peer_type;

        /* Derive the pseudo from the PEER IDENTITY, never from a transient RPA
         * or the stored pseudo_addr. bda may have been rewritten to the old
         * pseudo above; use air_peer as the on-air fallback. */
        btm_ble_pseudo_pick_peer_identity(match_rec, air_peer, air_peer_type, hash_peer, &hash_peer_type);

        /* Bring the link up on the real on-air address (air_peer), NOT the
         * possibly-rewritten bda. When the peer is already bonded under another
         * local identity, btm_ble_init_pseudo_addr() above rewrites bda to that
         * other identity's stored pseudo; using it as the deferred fallback
         * would make this second link collide with the first link's LCB / GATT
         * TCB (same remote_bd_addr) instead of getting its own, so the app would
         * never receive a CONNECT event for the second identity. air_peer is the
         * unique on-air address; finalize re-keys it to f(local, peer) at
         * adv-terminate. air_peer is also passed (last two real args) so the ACL
         * active_remote_addr is restored to the real on-air RPA for SC f5/f6. */
        btm_ble_pseudo_bringup_conn(handle, role, hash_peer, hash_peer_type,
                                    air_peer, air_peer_type, conn_interval, conn_latency,
                                    conn_timeout, match, air_peer, air_peer_type,
                                    pawr_adv_handle, pawr_sync_handle,
                                    "rpa", conn_bda);
    }
#else
    btm_ble_connected(bda, handle, HCI_ENCRYPT_MODE_DISABLED, role, bda_type, match);

    l2cble_conn_comp(handle, role, bda, bda_type, conn_interval,
                     conn_latency, conn_timeout,
                     pawr_adv_handle, pawr_sync_handle);
#endif

#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE)
    /* Multi-ADV: fix up p_acl->conn_addr / conn_addr_type from per-set state. */
    btm_ble_adjust_conn_addr_for_ext_adv(handle);
#endif /* (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE) */

    s_conn_enhanced = FALSE;
    s_conn_pawr_adv_handle = L2C_BLE_PAWR_ADV_HANDLE_NONE;
    s_conn_pawr_sync_handle = L2C_BLE_PAWR_SYNC_HANDLE_NONE;
    return;
}
#endif

/*******************************************************************************
**
** Function         btm_ble_connected
**
** Description      This function is when a LE connection to the peer device is
**                  established
**
** Returns          void
**
*******************************************************************************/
void btm_ble_connected (UINT8 *bda, UINT16 handle, UINT8 enc_mode, UINT8 role,
                        tBLE_ADDR_TYPE addr_type, BOOLEAN addr_matched)
{
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev (bda);
    tBTM_BLE_CB *p_cb = &btm_cb.ble_ctr_cb;
    UNUSED(addr_matched);

    BTM_TRACE_EVENT ("btm_ble_connected");

    /* Commenting out trace due to obf/compilation problems.
    */
#if (BT_USE_TRACES == TRUE)
    if (p_dev_rec) {
        BTM_TRACE_EVENT ("Security Manager: btm_ble_connected :  handle:%d  enc_mode:%d  bda:%x RName:%s",
                         handle,  enc_mode,
                         (bda[2] << 24) + (bda[3] << 16) + (bda[4] << 8) + bda[5],
                         p_dev_rec->sec_bd_name);

        BTM_TRACE_DEBUG ("btm_ble_connected sec_flags=0x%x", p_dev_rec->sec_flags);
    } else {
        BTM_TRACE_EVENT ("Security Manager: btm_ble_connected:   handle:%d  enc_mode:%d  bda:%x ",
                         handle,  enc_mode,
                         (bda[2] << 24) + (bda[3] << 16) + (bda[4] << 8) + bda[5]);
    }
#endif

#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
    /* Dual local-identity: a phone connecting through a SECOND local identity
     * exposes the SAME peer IRK, so btm_find_dev(bda) resolves the on-air RPA to
     * the FIRST identity's record, which belongs to a different, still-connected
     * handle. Reusing it here would steal that live link's record (overwrite its
     * ble_hci_handle and pseudo_addr) and break its encrypted session. Allocate a
     * fresh record instead; this deferred link is re-keyed to its own
     * f(local, peer) pseudo at adv-terminate finalize. */
    tBTM_SEC_DEV_REC *no_hijack_exclude = NULL;
    if (role == HCI_ROLE_SLAVE && p_dev_rec &&
        p_dev_rec->ble_hci_handle != BTM_SEC_INVALID_HANDLE &&
        p_dev_rec->ble_hci_handle != handle &&
        btm_handle_to_acl(p_dev_rec->ble_hci_handle) != NULL) {
        BLE_PSEUDO_DBG("connected: " BLE_PSEUDO_BDA_FMT " resolves to live handle 0x%x (rec %p);"
                       " alloc fresh rec for handle 0x%x (no hijack)",
                       BLE_PSEUDO_BDA(bda), p_dev_rec->ble_hci_handle, p_dev_rec, handle);
        /* Keep the live record we just refused to hijack out of the recycle
         * pool: when the device table is full btm_sec_alloc_dev() would call
         * btm_find_oldest_dev_ex(NULL) and could pick this very record (it does
         * not check for an active ACL), memset it and destroy the first
         * identity's keys/handle. Exclude it explicitly, mirroring
         * btm_ble_pseudo_finalize_local(). */
        no_hijack_exclude = p_dev_rec;
        p_dev_rec = NULL;
    }
#endif

    if (!p_dev_rec) {
        /* There is no device record for new connection.  Allocate one */
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
        if ((p_dev_rec = btm_sec_alloc_dev_ex (bda, no_hijack_exclude)) == NULL) {
            return;
        }
#else
        if ((p_dev_rec = btm_sec_alloc_dev (bda)) == NULL) {
            return;
        }
#endif
    } else { /* Update the timestamp for this device */
        p_dev_rec->timestamp = btm_cb.dev_rec_count++;
    }

    /* update device information */
    p_dev_rec->device_type |= BT_DEVICE_TYPE_BLE;
    p_dev_rec->ble_hci_handle = handle;
    p_dev_rec->ble.ble_addr_type = addr_type;
    /* update pseudo address */
    memcpy(p_dev_rec->ble.pseudo_addr, bda, BD_ADDR_LEN);

    p_dev_rec->role_master = FALSE;
    if (role == HCI_ROLE_MASTER) {
        p_dev_rec->role_master = TRUE;
    }

#if (defined BLE_PRIVACY_SPT && BLE_PRIVACY_SPT == TRUE)
    if (!addr_matched) {
        p_dev_rec->ble.active_addr_type = BTM_BLE_ADDR_PSEUDO;
    }

    if (p_dev_rec->ble.ble_addr_type == BLE_ADDR_RANDOM && !addr_matched) {
        memcpy(p_dev_rec->ble.cur_rand_addr, bda, BD_ADDR_LEN);
    }
#endif

    p_cb->inq_var.directed_conn = BTM_BLE_CONNECT_EVT;

    return;
}

#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
/*******************************************************************************
** Function         btm_ble_resolve_conn_local
**
** Description      Resolve the local identity (Public or fixed Static Random)
**                  that produced this peripheral connection from its ext-adv
**                  instance. Returns TRUE and fills id->local / local_type
**                  when the ext-adv instance is resolvable for the handle.
*******************************************************************************/
static BOOLEAN btm_ble_resolve_conn_local(UINT16 handle, tBLE_CONN_IDENTITY *id)
{
#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE)
    UINT8 inst = BTM_BleGetExtAdvInstByConHandle(handle);
    if (inst < MAX_BLE_ADV_INSTANCE) {
        tBLE_ADDR_TYPE own = extend_adv_cb.inst[inst].own_addr_type;
        tBLE_ADDR_TYPE idt = extend_adv_cb.inst[inst].id_addr_type;
        /* Host-RPA rewrite stores the on-air RPA in rand_addr. Only a static
         * random address is an identity; an RPA must not be used as one. */
        BOOLEAN static_set = extend_adv_cb.inst[inst].rand_addr_set &&
                BTM_BLE_IS_STATIC_RAND_BDA(extend_adv_cb.inst[inst].rand_addr);

        if (own == BLE_ADDR_PUBLIC || own == BLE_ADDR_PUBLIC_ID ||
                (!static_set && (idt == BLE_ADDR_PUBLIC || idt == BLE_ADDR_PUBLIC_ID))) {
            memcpy(id->local, controller_get_interface()->get_address()->address, BD_ADDR_LEN);
            id->local_type = BLE_ADDR_PUBLIC;
            return TRUE;
        } else if ((own == BLE_ADDR_RANDOM || own == BLE_ADDR_RANDOM_ID) && static_set) {
            memcpy(id->local, extend_adv_cb.inst[inst].rand_addr, BD_ADDR_LEN);
            id->local_type = BLE_ADDR_RANDOM;
            return TRUE;
        } else if (!static_set && idt == BLE_ADDR_RANDOM_ID &&
                   BTM_BLE_IS_STATIC_RAND_BDA(btm_cb.ble_ctr_cb.addr_mgnt_cb.static_rand_addr)) {
            memcpy(id->local, btm_cb.ble_ctr_cb.addr_mgnt_cb.static_rand_addr, BD_ADDR_LEN);
            id->local_type = BLE_ADDR_RANDOM;
            return TRUE;
        }
    }
#else
    UNUSED(handle);
    UNUSED(id);
#endif
    return FALSE;
}

/*******************************************************************************
** Function         btm_ble_make_conn_pseudo
**
** Description      Resolve the local identity, derive the Host pseudo and
**                  register the (handle -> pseudo, identity) side table.
**                  Returns TRUE and fills pseudo_out when a usable local
**                  identity is known; FALSE if the ext-adv instance is not
**                  yet resolvable (the connection then keeps using the real
**                  peer until btm_ble_pseudo_finalize_local() at adv-terminate).
*******************************************************************************/
static BOOLEAN btm_ble_make_conn_pseudo(UINT16 handle, BD_ADDR real_peer,
                                        tBLE_ADDR_TYPE peer_type, BD_ADDR pseudo_out)
{
    tBLE_CONN_IDENTITY id;

    memset(&id, 0, sizeof(id));
    memcpy(id.peer, real_peer, BD_ADDR_LEN);
    id.peer_type = peer_type;

    if (!btm_ble_resolve_conn_local(handle, &id)) {
        return FALSE;
    }

    btm_ble_identity_to_pseudo(&id, pseudo_out);
    /* The pseudo is already traced by btm_ble_identity_to_pseudo() and
     * btm_ble_conn_identity_register() via BLE_PSEUDO_DBG. */
    return btm_ble_conn_identity_register(handle, &id, pseudo_out, TRUE);
}

/*******************************************************************************
** Function         btm_ble_pseudo_rekey_link
**
** Description      Re-key the whole per-link chain (GATT TCB, L2CAP LCB, ACL,
**                  device record) from its current index address to the given
**                  pseudo, consistently. ACL active_remote_addr (real on-air
**                  address) is left untouched so SMP cryptography stays valid.
*******************************************************************************/
static void btm_ble_pseudo_rekey_link(UINT16 handle, tACL_CONN *p_acl, const BD_ADDR pseudo)
{
    if (p_acl == NULL || memcmp(p_acl->remote_addr, pseudo, BD_ADDR_LEN) == 0) {
        return;
    }

    BLE_PSEUDO_DBG("re-key: handle=0x%x " BLE_PSEUDO_BDA_FMT " -> " BLE_PSEUDO_BDA_FMT,
                   handle, BLE_PSEUDO_BDA(p_acl->remote_addr), BLE_PSEUDO_BDA(pseudo));

    tGATT_TCB *p_tcb = gatt_find_tcb_by_addr(p_acl->remote_addr, BT_TRANSPORT_LE);
    if (p_tcb) {
        memcpy(p_tcb->peer_bda, pseudo, BD_ADDR_LEN);
    }

    tL2C_LCB *p_lcb = l2cu_find_lcb_by_handle(handle);
    if (p_lcb) {
        memcpy(p_lcb->remote_bd_addr, pseudo, BD_ADDR_LEN);
    }

    tBTM_SEC_DEV_REC *p_rec = btm_find_dev_by_handle(handle);
    if (p_rec) {
        memcpy(p_rec->bd_addr, pseudo, BD_ADDR_LEN);
        memcpy(p_rec->ble.pseudo_addr, pseudo, BD_ADDR_LEN);

        /* Remove any OTHER device record that still carries this same pseudo
         * (a stale duplicate left by an earlier pairing of the same
         * (local,peer)). Keeping it would let btm_find_dev() return the stale
         * record with an old LTK on a later encrypted reconnect -> MIC failure.
         * Only exact-pseudo duplicates are removed, so other local identities
         * (different pseudo) are never touched. */
        list_node_t *p_node = list_begin(btm_cb.p_sec_dev_rec_list);
        while (p_node) {
            tBTM_SEC_DEV_REC *p_dup = list_node(p_node);
            p_node = list_next(p_node);
            if (p_dup != p_rec && (p_dup->sec_flags & BTM_SEC_IN_USE) &&
                memcmp(p_dup->bd_addr, pseudo, BD_ADDR_LEN) == 0) {
                BLE_PSEUDO_DBG("re-key: drop stale dup rec %p for pseudo " BLE_PSEUDO_BDA_FMT,
                               p_dup, BLE_PSEUDO_BDA(pseudo));
                /* Use the canonical free path so the stale LTK / BLE keys are
                 * zeroed before the record memory is released; it also removes
                 * the record from the list once BTM_SEC_IN_USE is cleared. */
                btm_sec_free_dev(p_dup, BT_TRANSPORT_LE);
            }
        }
    }

    memcpy(p_acl->remote_addr, pseudo, BD_ADDR_LEN);
    BLE_PSEUDO_DBG("re-key: done handle=0x%x tcb=%p lcb=%p rec=%p", handle, p_tcb, p_lcb, p_rec);
}

/*******************************************************************************
** Function         btm_ble_pseudo_pick_peer_identity
**
** Description      Choose the STABLE peer identity to feed into the pseudo
**                  hash. A phone that connects with an RPA exposes a different
**                  address on every connection, so hashing the on-air address
**                  would make the pseudo (and therefore the bond key) drift on
**                  every reconnect. Prefer the resolved IRK Identity Address
**                  (ble.static_addr, learned from SMP Identity / PID) and only
**                  fall back to the on-air address before pairing.
*******************************************************************************/
static void btm_ble_pseudo_pick_peer_identity(tBTM_SEC_DEV_REC *p_rec, const BD_ADDR on_air,
                                              UINT8 on_air_type,
                                              BD_ADDR peer_out, UINT8 *p_peer_type)
{
    const BD_ADDR zero = {0};
    if (p_rec && (p_rec->ble.key_type & BTM_LE_KEY_PID) &&
        memcmp(p_rec->ble.static_addr, zero, BD_ADDR_LEN) != 0) {
        memcpy(peer_out, p_rec->ble.static_addr, BD_ADDR_LEN);
        *p_peer_type = p_rec->ble.static_addr_type;
        BLE_PSEUDO_DBG("pick_peer: use IDENTITY " BLE_PSEUDO_BDA_FMT " (type %u, key_type=0x%x)",
                       BLE_PSEUDO_BDA(peer_out), *p_peer_type, p_rec->ble.key_type);
    } else {
        memcpy(peer_out, on_air, BD_ADDR_LEN);
        *p_peer_type = on_air_type;
        BLE_PSEUDO_DBG("pick_peer: use ON-AIR " BLE_PSEUDO_BDA_FMT " (no PID yet; rec=%p key_type=0x%x)",
                       BLE_PSEUDO_BDA(peer_out), p_rec, p_rec ? p_rec->ble.key_type : 0);
    }
}

/*******************************************************************************
** Function         btm_ble_pseudo_finalize_local
**
** Description      Second-phase finalize, called from the LE Advertising Set
**                  Terminated handler. When the ext-adv instance was not yet
**                  resolvable at LE Connection Complete, the link was kept on
**                  the real peer address. Now that ter_con_handle is set the
**                  instance is known: derive the pseudo and re-key the link.
*******************************************************************************/
void btm_ble_pseudo_finalize_local(UINT16 handle)
{
    tBTM_BLE_CONN_IDENTITY ent;

    if (btm_ble_conn_identity_get_by_handle(handle, &ent) && ent.local_ready) {
        BLE_PSEUDO_DBG("finalize: handle=0x%x already keyed, skip", handle);
        return;     /* already keyed at connection complete */
    }

    tACL_CONN *p_acl = btm_handle_to_acl(handle);
    if (p_acl == NULL || p_acl->transport != BT_TRANSPORT_LE ||
        p_acl->link_role != HCI_ROLE_SLAVE) {
        BLE_PSEUDO_DBG("finalize: handle=0x%x no LE slave ACL, skip (p_acl=%p)", handle, p_acl);
        return;
    }

    tBTM_SEC_DEV_REC *p_cur = btm_find_dev_by_handle(handle);

    /* Pick the record that carries the peer Identity. Normally that is p_cur,
     * but when btm_ble_connected() took the no-hijack path it allocated a FRESH,
     * key-less record for this handle (because the on-air RPA IRK-resolved to
     * ANOTHER live identity's bonded record). That fresh record has no PID, so
     * feeding it to pick_peer would fall back to the transient on-air RPA and
     * derive the WRONG pseudo - on an already-bonded reconnect there is no SMP
     * pairing to re-key it, so the stored LTK is never found and the link fails.
     * Recover the stable Identity by IRK-resolving the on-air RPA against the
     * bonded records (all of this phone's local-identity bonds share one IRK /
     * Identity). The local identity still comes from the adv set below, so any
     * matching bond yields the correct (local, Identity) pseudo. */
    tBTM_SEC_DEV_REC *p_id_rec = p_cur;
    if (p_id_rec == NULL || !(p_id_rec->ble.key_type & BTM_LE_KEY_PID)) {
        list_node_t *p_node = list_begin(btm_cb.p_sec_dev_rec_list);
        while (p_node) {
            tBTM_SEC_DEV_REC *p_r = list_node(p_node);
            p_node = list_next(p_node);
            if (p_r != p_cur && (p_r->sec_flags & BTM_SEC_IN_USE) &&
                (p_r->ble.key_type & BTM_LE_KEY_PID) &&
                btm_ble_addr_resolvable(p_acl->active_remote_addr, p_r)) {
                BLE_PSEUDO_DBG("finalize: handle=0x%x recover identity from bonded rec %p (cur %p has no PID)",
                               handle, p_r, p_cur);
                p_id_rec = p_r;
                break;
            }
        }
    }

    tBLE_CONN_IDENTITY id;
    memset(&id, 0, sizeof(id));
    /* Hash on the stable peer identity (static_addr) once known; this keeps the
     * pseudo constant across the peer's RPA rotation. Before pairing (first
     * ever connection) only the on-air RPA is known; PID will re-key later. */
    btm_ble_pseudo_pick_peer_identity(p_id_rec, p_acl->active_remote_addr, p_acl->active_remote_addr_type,
                                      id.peer, &id.peer_type);

    if (!btm_ble_resolve_conn_local(handle, &id)) {
        BLE_PSEUDO_DBG("finalize: handle=0x%x local STILL unknown, give up", handle);
        return;     /* instance still unknown; nothing we can do */
    }

    BD_ADDR pseudo;
    btm_ble_identity_to_pseudo(&id, pseudo);

    if (!btm_ble_conn_identity_register(handle, &id, pseudo, TRUE)) {
        BTM_TRACE_ERROR("%s: handle=0x%x side-table full, disconnect to avoid re-key without tracking",
                        __func__, handle);
        btm_sec_disconnect(handle, HCI_ERR_HOST_REJECT_RESOURCES);
        return;
    }

    /* Bind this link to the device record that belongs to `pseudo` WITHOUT
     * hijacking another local identity's bonded record (a phone connecting to
     * a second local identity resolves to the first identity's record via its
     * shared IRK, so btm_ble_connected() may have reused the wrong record). At
     * this point pairing has not started, so no BLE keys can be lost. If the
     * current record only holds a classic link key, allocate a separate entry
     * so in-place re-key does not overwrite bd_addr and orphan the BR/EDR bond.
     */
    tBTM_SEC_DEV_REC *p_tgt = btm_find_dev(pseudo);
    if (p_tgt && p_tgt != p_cur) {
        if (p_cur) {
            p_cur->ble_hci_handle = BTM_SEC_INVALID_HANDLE;
            p_tgt->ble.ble_addr_type = p_cur->ble.ble_addr_type;
            /* p_cur was a fresh, key-less placeholder allocated by
             * btm_ble_connected()'s no-hijack path. Now that the link is bound
             * to the bonded target record, release the placeholder so it does
             * not linger as an orphan (BTM_SEC_IN_USE with an invalid handle and
             * a stale on-air RPA) consuming a device-record slot. Its
             * ble_addr_type was copied to p_tgt above. Guard on "no bond" so a
             * record that still holds BLE keys or a BR/EDR link key is never
             * destroyed (that case is handled by the separate-alloc branch). */
            if (!p_cur->ble.key_type &&
                !(p_cur->sec_flags & BTM_SEC_LINK_KEY_KNOWN)) {
                btm_sec_free_dev(p_cur, BT_TRANSPORT_LE);
                p_cur = NULL;
            }
        } else {
            p_tgt->ble.ble_addr_type = p_acl->active_remote_addr_type;
        }
        p_tgt->ble_hci_handle = handle;
        p_tgt->device_type |= BT_DEVICE_TYPE_BLE;
        BLE_PSEUDO_DBG("finalize: handle=0x%x bind to existing rec for pseudo", handle);
    } else if (p_tgt == NULL && p_cur &&
               (p_cur->ble.key_type || (p_cur->sec_flags & BTM_SEC_LINK_KEY_KNOWN)) &&
               memcmp(p_cur->bd_addr, pseudo, BD_ADDR_LEN) != 0) {
        UINT8 saved_addr_type = p_cur->ble.ble_addr_type;
        tBTM_SEC_DEV_REC *p_new = btm_sec_alloc_dev_ex(pseudo, p_cur);
        if (p_new) {
            p_new->ble_hci_handle = handle;
            p_new->device_type |= BT_DEVICE_TYPE_BLE;
            p_new->ble.ble_addr_type = saved_addr_type;
            memcpy(p_new->ble.pseudo_addr, pseudo, BD_ADDR_LEN);
            if (p_new != p_cur) {
                p_cur->ble_hci_handle = BTM_SEC_INVALID_HANDLE;
            }
            BLE_PSEUDO_DBG("finalize: handle=0x%x alloc separate rec for pseudo (no hijack)", handle);
        } else {
            BTM_TRACE_ERROR("%s: handle=0x%x alloc failed, disconnect to avoid cross-identity key corruption",
                            __func__, handle);
            btm_sec_disconnect(handle, HCI_ERR_HOST_REJECT_RESOURCES);
            return;
        }
    } else if (p_tgt == NULL && p_cur == NULL) {
        /* A concurrent connection IRK-resolved to the same bonded record and
         * overwrote ble_hci_handle, orphaning this link. Allocate a fresh entry. */
        tBTM_SEC_DEV_REC *p_new = btm_sec_alloc_dev(pseudo);
        if (p_new) {
            p_new->ble_hci_handle = handle;
            p_new->device_type |= BT_DEVICE_TYPE_BLE;
            p_new->ble.ble_addr_type = p_acl->active_remote_addr_type;
            memcpy(p_new->ble.pseudo_addr, pseudo, BD_ADDR_LEN);
            BLE_PSEUDO_DBG("finalize: handle=0x%x alloc rec for orphan link", handle);
        } else {
            BTM_TRACE_ERROR("%s: handle=0x%x alloc failed, disconnect to avoid missing sec record",
                            __func__, handle);
            btm_sec_disconnect(handle, HCI_ERR_HOST_REJECT_RESOURCES);
            return;
        }
    } else {
        BLE_PSEUDO_DBG("finalize: handle=0x%x in-place key cur rec (tgt=%p cur=%p)", handle, p_tgt, p_cur);
    }

    /* Re-key the address chain (GATT/LCB/ACL + the now-correct dev record). */
    btm_ble_pseudo_rekey_link(handle, p_acl, pseudo);
}

/*******************************************************************************
** Function         btm_ble_pseudo_apply_identity
**
** Description      Called from SMP when the peer's Identity Address (PID) is
**                  received during pairing. If the link was keyed earlier from
**                  a transient RPA, re-derive the pseudo from the now known
**                  stable identity and re-key the link in place (the in-flight
**                  pairing keys stay in the same record). Returns TRUE and
**                  fills new_pseudo when the pseudo changed, so the SMP caller
**                  can update smp_cb.pairing_bda to keep pairing consistent.
*******************************************************************************/
BOOLEAN btm_ble_pseudo_apply_identity(UINT16 handle, const BD_ADDR identity,
                                      UINT8 id_type, BD_ADDR new_pseudo)
{
    tBTM_BLE_CONN_IDENTITY ent;
    const BD_ADDR zero = {0};

    if (!btm_ble_conn_identity_get_by_handle(handle, &ent) ||
        identity == NULL || memcmp(identity, zero, BD_ADDR_LEN) == 0) {
        return FALSE;
    }

    tBLE_CONN_IDENTITY id = ent.id;
    memcpy(id.peer, identity, BD_ADDR_LEN);
    id.peer_type = id_type;

    btm_ble_identity_to_pseudo(&id, new_pseudo);
    if (memcmp(new_pseudo, ent.pseudo, BD_ADDR_LEN) == 0) {
        BLE_PSEUDO_DBG("apply_identity: handle=0x%x pseudo unchanged (already on identity)", handle);
        return FALSE;
    }

    BLE_PSEUDO_DBG("apply_identity: handle=0x%x identity=" BLE_PSEUDO_BDA_FMT
                   " re-key " BLE_PSEUDO_BDA_FMT " -> " BLE_PSEUDO_BDA_FMT,
                   handle, BLE_PSEUDO_BDA(identity),
                   BLE_PSEUDO_BDA(ent.pseudo), BLE_PSEUDO_BDA(new_pseudo));

    if (!btm_ble_conn_identity_register(handle, &id, new_pseudo, ent.local_ready)) {
        BTM_TRACE_ERROR("%s: handle=0x%x side-table update failed, skip re-key", __func__, handle);
        return FALSE;
    }
    /* Keys already delivered to the host used ent.pseudo. Keep that address so
     * BTC can retarget the pending set instead of dropping it. */
    btm_ble_pseudo_remember_previous(handle, ent.pseudo);
    btm_ble_pseudo_rekey_link(handle, btm_handle_to_acl(handle), new_pseudo);
    return TRUE;
}
#endif /* BLE_PERIPH_PSEUDO_ADDR_BOND */

/*****************************************************************************
**  Function        btm_ble_conn_complete
**
**  Description     LE connection complete.
**
******************************************************************************/
void btm_ble_conn_complete(UINT8 *p, UINT16 evt_len, BOOLEAN enhanced, BOOLEAN enhanced_v2)
{
#if (BLE_PRIVACY_SPT == TRUE )
    UINT8       *p_data = p, peer_addr_type;
#endif  ///BLE_PRIVACY_SPT == TRUE
    UINT8       role, status, bda_type;
    UINT16      handle;
    BD_ADDR     bda;
    BD_ADDR     local_rpa, peer_rpa;
    UINT16      conn_interval, conn_latency, conn_timeout;
    BOOLEAN     match = FALSE;
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
    BD_ADDR     pseudo_real_peer;       /* controller-reported peer, before any pseudo_addr merge */
    UINT8       pseudo_peer_type;       /* controller-reported peer type, before any rewrite */
    BOOLEAN     pseudo_peer_valid = FALSE;
    BD_ADDR     conn_index_bda;         /* address actually used to index ACL/dev_rec (pseudo or real) */
#endif
    UINT8       pawr_adv_handle = L2C_BLE_PAWR_ADV_HANDLE_NONE;
    UINT16      pawr_sync_handle = L2C_BLE_PAWR_SYNC_HANDLE_NONE;
    tL2C_LCB    *p_failed_lcb = NULL;   /* LCB of an attempt the controller ended by itself, see the failure arm */

    if (evt_len < 11) {
        BTM_TRACE_ERROR("%s: invalid evt_len %u (need >= 11)", __func__, evt_len);
        btm_ble_set_conn_st(BLE_CONN_IDLE);
        return;
    }

    STREAM_TO_UINT8   (status, p);
    STREAM_TO_UINT16   (handle, p);
    STREAM_TO_UINT8    (role, p);
    STREAM_TO_UINT8    (bda_type, p);
    STREAM_TO_BDADDR   (bda, p);
    BTM_TRACE_DEBUG("status=%d handle=%d role=%d bda_type=%d bda="MACSTR"",
        status, handle, role, bda_type, MAC2STR(bda));
    if (status == 0) {
        if (!btm_ble_conn_comp_evt_len_valid(evt_len, enhanced, enhanced_v2)) {
            btm_ble_set_conn_st(BLE_CONN_IDLE);
            return;
        }
        if (enhanced) {
            STREAM_TO_BDADDR   (local_rpa, p);
            STREAM_TO_BDADDR   (peer_rpa, p);
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
            BLE_PSEUDO_DBG("conn_complete[enh]: handle=0x%x reported_peer=" BLE_PSEUDO_BDA_FMT
                           " local_rpa=" BLE_PSEUDO_BDA_FMT " peer_rpa(on-air)=" BLE_PSEUDO_BDA_FMT,
                           HCID_GET_HANDLE(handle), BLE_PSEUDO_BDA(bda),
                           BLE_PSEUDO_BDA(local_rpa), BLE_PSEUDO_BDA(peer_rpa));
#endif
#if (CONTROLLER_RPA_LIST_ENABLE == TRUE)
            BD_ADDR dummy_bda = {0};
            /* For controller generates RPA, if resolving list contains no matching entry, it use identity address.
             * So we should update own addr type in Host */
            if (memcmp(local_rpa, dummy_bda, BD_ADDR_LEN)) {
                btm_cb.ble_ctr_cb.addr_mgnt_cb.own_addr_type |= (BLE_ADDR_TYPE_ID_BIT);
                BTM_UpdateAddrInfor(btm_cb.ble_ctr_cb.addr_mgnt_cb.own_addr_type, local_rpa);
            } else {
                btm_cb.ble_ctr_cb.addr_mgnt_cb.own_addr_type &= (~BLE_ADDR_TYPE_ID_BIT);
            }
#endif
        }
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
        /* Capture the controller-reported peer now: btm_identity_addr_to_random_pseudo()
         * may rewrite bda/bda_type for a bonded peer, which would make the
         * (local, peer) hash drift on reconnect. */
        pseudo_peer_type = bda_type;
        memcpy(pseudo_real_peer, bda, BD_ADDR_LEN);
        pseudo_peer_valid = TRUE;
#endif
#if (BLE_PRIVACY_SPT == TRUE )
        peer_addr_type = bda_type;
        match = btm_identity_addr_to_random_pseudo (bda, &bda_type, FALSE);

        /* possibly receive connection complete with resolvable random on
           slave role while the device has been paired */

        /* It will cause that scanner doesn't send scan request to advertiser
        * which has sent IRK to us and we have stored the IRK in controller.
        * It is a hardware limitation. The preliminary solution is not to
        * send key to the controller, but to resolve the random address in host.
        * so we need send the real address information to controller to connect.
        * Once the connection is successful, resolve device address whether it is
        * slave or master*/

#if CONTROLLER_RPA_LIST_ENABLE
        if (!match && role == HCI_ROLE_SLAVE && bda_type != BLE_ADDR_PUBLIC && BTM_BLE_IS_RESOLVE_BDA(bda)) {
#else
        if (!match && bda_type != BLE_ADDR_PUBLIC && BTM_BLE_IS_RESOLVE_BDA(bda)) {
#endif
            // save the enhanced value to used in btm_ble_resolve_random_addr_on_conn_cmpl func.
            STREAM_TO_UINT16   (conn_interval, p);
            STREAM_TO_UINT16   (conn_latency, p);
            STREAM_TO_UINT16   (conn_timeout, p);
            btm_ble_parse_pawr_conn_handles(&p, enhanced, enhanced_v2,
                                            &s_conn_pawr_adv_handle, &s_conn_pawr_sync_handle);
            s_conn_enhanced = enhanced;
            btm_ble_resolve_random_addr(bda, btm_ble_resolve_random_addr_on_conn_cmpl, p_data);
        } else
#endif
        {
            STREAM_TO_UINT16   (conn_interval, p);
            STREAM_TO_UINT16   (conn_latency, p);
            STREAM_TO_UINT16   (conn_timeout, p);
            btm_ble_parse_pawr_conn_handles(&p, enhanced, enhanced_v2,
                                            &pawr_adv_handle, &pawr_sync_handle);
            handle = HCID_GET_HANDLE (handle);

#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
            {
                BD_ADDR hash_peer;
                UINT8   hash_peer_type;
                tBTM_SEC_DEV_REC *p_rec = NULL;

#if (BLE_PRIVACY_SPT == TRUE)
                if (match) {
                    p_rec = btm_find_dev_by_identity_addr(pseudo_real_peer, pseudo_peer_type);
                }
#endif
                /* Same stable-identity pick as the RPA async path and finalize. */
                btm_ble_pseudo_pick_peer_identity(p_rec,
                                                  pseudo_peer_valid ? pseudo_real_peer : bda,
                                                  pseudo_peer_type,
                                                  hash_peer, &hash_peer_type);
                /* Bring the link up on the controller-reported peer captured
                 * BEFORE btm_identity_addr_to_random_pseudo() rewrote bda. For a
                 * peer already bonded under another local identity that rewrite
                 * turns bda into the other identity's stored pseudo; using it as
                 * the deferred fallback would collide this link's LCB / GATT TCB
                 * with the already-connected identity (no CONNECT event, no
                 * encryption). pseudo_real_peer is unique on-air; finalize re-keys
                 * it to f(local, peer). No air_peer restore here: this branch did
                 * not run host RPA resolution, so the index address already is the
                 * real on-air address. */
                btm_ble_pseudo_bringup_conn(handle, role, hash_peer, hash_peer_type,
                                            pseudo_peer_valid ? pseudo_real_peer : bda,
                                            pseudo_peer_valid ? pseudo_peer_type : bda_type,
                                            conn_interval, conn_latency,
                                            conn_timeout, match, NULL, 0,
                                            pawr_adv_handle, pawr_sync_handle,
                                            "sync", conn_index_bda);
            }
#else
            btm_ble_connected(bda, handle, HCI_ENCRYPT_MODE_DISABLED, role, bda_type, match);
            l2cble_conn_comp(handle, role, bda, bda_type, conn_interval,
                             conn_latency, conn_timeout,
                             pawr_adv_handle, pawr_sync_handle);
#endif

#if (BLE_PRIVACY_SPT == TRUE)
            if (enhanced) {
#if (BLE_PERIPH_PSEUDO_ADDR_BOND == TRUE)
                /* Use the connection index address (pseudo when keyed) so the
                 * ACL / device record lookups inside the refresh helpers hit
                 * the right entry. */
                btm_ble_refresh_local_resolvable_private_addr(conn_index_bda, local_rpa);

                if (peer_addr_type & BLE_ADDR_TYPE_ID_BIT) {
                    btm_ble_refresh_peer_resolvable_private_addr(conn_index_bda, peer_rpa, BLE_ADDR_RANDOM);
                }
#else
                btm_ble_refresh_local_resolvable_private_addr(bda, local_rpa);

                if (peer_addr_type & BLE_ADDR_TYPE_ID_BIT) {
                    btm_ble_refresh_peer_resolvable_private_addr(bda, peer_rpa, BLE_ADDR_RANDOM);
                }
#endif
            }
#endif

#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE)
            /* Multi-ADV: must run AFTER the global-addr_mgnt_cb defaults above
             * so per-set state wins for connections produced by an ext-adv set. */
            btm_ble_adjust_conn_addr_for_ext_adv(handle);
#endif /* (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == TRUE) */
        }
    } else {
        role = HCI_ROLE_UNKNOWN;
        if (status != HCI_ERR_DIRECTED_ADVERTISING_TIMEOUT) {
            btm_ble_set_conn_st(BLE_CONN_IDLE);
#if (defined BLE_PRIVACY_SPT && BLE_PRIVACY_SPT == TRUE)
            btm_ble_disable_resolving_list(BTM_BLE_RL_INIT, TRUE);
#endif
            /* After a cancel or a host timeout the attempt's LCB is already released, so one that
             * still connects belongs to an attempt the controller ended by itself. Find it by the
             * address of the running attempt, not by the event's handle, which names no link, and
             * do it here: btm_ble_update_mode_operation() below may start the next waiting open
             * and change ble_connecting_bda. */
            if (l2cb.is_ble_connecting) {
                p_failed_lcb = l2cu_find_lcb_by_bd_addr(l2cb.ble_connecting_bda, BT_TRANSPORT_LE);
                /* Only an LCB still connecting as central; leave it alone if the peer connected to
                 * us meanwhile (link up as a peripheral) */
                if (p_failed_lcb != NULL &&
                        (p_failed_lcb->link_state != LST_CONNECTING ||
                         (p_failed_lcb->link_role == HCI_ROLE_SLAVE && BTM_LE_ACL_IS_CONNECTED(l2cb.ble_connecting_bda)))) {
                    p_failed_lcb = NULL;
                }
            }
        } else {
#if (defined BLE_PRIVACY_SPT && BLE_PRIVACY_SPT == TRUE)
            btm_cb.ble_ctr_cb.inq_var.adv_mode  = BTM_BLE_ADV_DISABLE;
            btm_ble_disable_resolving_list(BTM_BLE_RL_ADV, TRUE);
#endif
        }

    }

    BOOLEAN bg_con = btm_ble_update_mode_operation(role, bda, status);
    if (status != HCI_SUCCESS && !bg_con) {
        if (status != HCI_ERR_DIRECTED_ADVERTISING_TIMEOUT) {
            BTM_Recovery_Pre_State();
        }
#if (BLE_50_FEATURE_SUPPORT == TRUE) && (BLE_50_EXTEND_ADV_EN == TRUE)
        /* A peripheral attempt that failed to be established ended its advertising set, which
         * remembers the handle the controller gave the attempt: restart the set, as before, unless
         * a live link holds that handle */
        if (btm_ble_inter_get() && status == HCI_ERR_CONN_FAILED_ESTABLISHMENT &&
                l2cu_find_lcb_by_handle(handle) == NULL) {
            BTM_BleStartExtAdvRestart(handle);
        }
#endif
        if (p_failed_lcb != NULL) {
            /* Try again, or report the failure when the retries are used up. The LCB goes back to
             * the state of a new one, because the retry may only be queued behind another open. */
            p_failed_lcb->link_state = LST_DISCONNECTED;
            p_failed_lcb->disc_reason = status;
#if (GATTC_CONNECT_RETRY_EN == TRUE)
            if (p_failed_lcb->retry_create_con++ < GATTC_CONNECT_RETRY_COUNT &&
                    l2cu_create_conn(p_failed_lcb, BT_TRANSPORT_LE)) {
                return;
            }
#endif
            /* Give up: tell the dynamic channels that waited for this link, as the link timeout
             * does. The block is disconnecting meanwhile, so an open that an application starts
             * from the callback becomes its pending channel, as on a disconnect, and the block is
             * used again for a new attempt if one was started, else released */
            p_failed_lcb->link_state = LST_DISCONNECTING;
            l2c_link_acl_disconnected(p_failed_lcb, &status);
            p_failed_lcb->link_state = LST_DISCONNECTED;
            if (p_failed_lcb->ccb_queue.p_first_ccb != NULL || p_failed_lcb->p_pending_ccb != NULL) {
                p_failed_lcb->p_pending_ccb = NULL;
                p_failed_lcb->retry_create_con = 0;
                if (l2cu_create_conn(p_failed_lcb, BT_TRANSPORT_LE)) {
                    return;
                }
            }
            l2cu_release_lcb(p_failed_lcb);
        }
    }
}



/*****************************************************************************
** Function btm_ble_create_ll_conn_complete
**
** Description LE connection complete.
**
******************************************************************************/
void btm_ble_create_ll_conn_complete (UINT8 status)
{
    if (status != HCI_SUCCESS) {
        btm_ble_set_conn_st(BLE_CONN_IDLE);
        btm_ble_update_mode_operation(HCI_ROLE_UNKNOWN, NULL, status);
        if(l2cb.is_ble_connecting) {
            /* see L2CA_CancelBleConnectReq() */
            tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(l2cb.ble_connecting_bda, BT_TRANSPORT_LE);
            /* Do not remove lcb if an LE link is already up as a peripheral */
            if (p_lcb != NULL &&
                    !(p_lcb->link_role == HCI_ROLE_SLAVE && BTM_LE_ACL_IS_CONNECTED(l2cb.ble_connecting_bda))) {
                p_lcb->disc_reason = L2CAP_CONN_CANCEL;
                l2cu_release_lcb (p_lcb);
            }
        }
    }
}

/*****************************************************************************
** Function btm_ble_create_conn_cancel_complete
**
** Description LE connection cancel complete.
**
******************************************************************************/
void btm_ble_create_conn_cancel_complete (UINT8 *p)
{
    UINT8       status;

    STREAM_TO_UINT8 (status, p);

    if (btm_ble_get_conn_st() == BLE_CONN_CANCEL) {
        btm_ble_set_conn_st (BLE_CONN_IDLE);
    }
    UNUSED(status);
}

/*****************************************************************************
**  Function        btm_proc_smp_cback
**
**  Description     This function is the SMP callback handler.
**
******************************************************************************/
#if (SMP_INCLUDED == TRUE)
UINT8 btm_proc_smp_cback(tSMP_EVT event, BD_ADDR bd_addr, tSMP_EVT_DATA *p_data)
{
    tBTM_SEC_DEV_REC    *p_dev_rec = btm_find_dev (bd_addr);
    UINT8 res = 0;

    BTM_TRACE_DEBUG ("btm_proc_smp_cback event = %d", event);

    if (p_dev_rec != NULL) {
        switch (event) {
        case SMP_IO_CAP_REQ_EVT:
            btm_ble_io_capabilities_req(p_dev_rec, (tBTM_LE_IO_REQ *)&p_data->io_req);
            break;

        case SMP_BR_KEYS_REQ_EVT:
            btm_ble_br_keys_req(p_dev_rec, (tBTM_LE_IO_REQ *)&p_data->io_req);
            break;

        case SMP_PASSKEY_REQ_EVT:
        case SMP_PASSKEY_NOTIF_EVT:
        case SMP_OOB_REQ_EVT:
        case SMP_NC_REQ_EVT:
        case SMP_SC_OOB_REQ_EVT:
        /* fall through */
        case SMP_SEC_REQUEST_EVT:
            if (event == SMP_SEC_REQUEST_EVT && btm_cb.pairing_state != BTM_PAIR_STATE_IDLE) {
                BTM_TRACE_DEBUG("%s: Ignoring SMP Security request", __func__);
                break;
            }
            memcpy (btm_cb.pairing_bda, bd_addr, BD_ADDR_LEN);
            p_dev_rec->sec_state = BTM_SEC_STATE_AUTHENTICATING;
            btm_cb.pairing_flags |= BTM_PAIR_FLAGS_LE_ACTIVE;
        /* fall through */

        case SMP_COMPLT_EVT:
            if (btm_cb.api.p_le_callback) {
                /* the callback function implementation may change the IO capability... */
                BTM_TRACE_DEBUG ("btm_cb.api.p_le_callback=%p", btm_cb.api.p_le_callback );
                (*btm_cb.api.p_le_callback) (event, bd_addr, (tBTM_LE_EVT_DATA *)p_data);
            }

            if (event == SMP_COMPLT_EVT) {
                /* Sample before the success path below clears sec_state.
                   ENCRYPTING means BTM_SetEncryption armed p_callback for this
                   LE encryption; btm_ble_link_encrypted() still delivers it. */
                BOOLEAN le_enc_armed = (p_dev_rec->sec_state == BTM_SEC_STATE_ENCRYPTING);

                BTM_TRACE_DEBUG ("evt=SMP_COMPLT_EVT before update sec_level=0x%x sec_flags=0x%x", p_data->cmplt.sec_level , p_dev_rec->sec_flags );

                res = (p_data->cmplt.reason == SMP_SUCCESS) ? BTM_SUCCESS : BTM_ERR_PROCESSING;

                BTM_TRACE_DEBUG ("after update result=%d sec_level=0x%x sec_flags=0x%x",
                                 res, p_data->cmplt.sec_level , p_dev_rec->sec_flags );

                if (p_data->cmplt.is_pair_cancel && btm_cb.api.p_bond_cancel_cmpl_callback ) {
                    BTM_TRACE_DEBUG ("Pairing Cancel completed");
                    (*btm_cb.api.p_bond_cancel_cmpl_callback)(BTM_SUCCESS);
                }
#if BTM_BLE_CONFORMANCE_TESTING == TRUE
                if (res != BTM_SUCCESS) {
                    if (!btm_cb.devcb.no_disc_if_pair_fail && p_data->cmplt.reason != SMP_CONN_TOUT) {
                        BTM_TRACE_DEBUG ("Pairing failed - prepare to remove ACL");
                        l2cu_start_post_bond_timer(p_dev_rec->ble_hci_handle);
                    } else {
                        BTM_TRACE_DEBUG ("Pairing failed - Not Removing ACL");
                        p_dev_rec->sec_state = BTM_SEC_STATE_IDLE;
                    }
                }
#else
                if (res != BTM_SUCCESS && p_data->cmplt.reason != SMP_CONN_TOUT) {
                    BTM_TRACE_DEBUG ("Pairing failed - prepare to remove ACL");
                    l2cu_start_post_bond_timer(p_dev_rec->ble_hci_handle);
                }
#endif

                BTM_TRACE_DEBUG ("btm_cb pairing_state=%x pairing_flags=%x",
                                 btm_cb.pairing_state,
                                 btm_cb.pairing_flags);
                BTM_TRACE_DEBUG ("btm_cb.pairing_bda %02x:%02x:%02x:%02x:%02x:%02x",
                                 btm_cb.pairing_bda[0], btm_cb.pairing_bda[1], btm_cb.pairing_bda[2],
                                 btm_cb.pairing_bda[3], btm_cb.pairing_bda[4], btm_cb.pairing_bda[5]);

                /* Reset btm state only if the callback address matches pairing address*/
                if (memcmp(bd_addr, btm_cb.pairing_bda, BD_ADDR_LEN) == 0) {
                    memset (btm_cb.pairing_bda, 0xff, BD_ADDR_LEN);
                    btm_cb.pairing_state = BTM_PAIR_STATE_IDLE;
                    btm_cb.pairing_flags = 0;
                }

                if (res == BTM_SUCCESS) {
                    p_dev_rec->sec_state = BTM_SEC_STATE_IDLE;
#if (defined BLE_PRIVACY_SPT && BLE_PRIVACY_SPT == TRUE)
                    /* add all bonded device into resolving list if IRK is available*/
                    btm_ble_resolving_list_load_dev(p_dev_rec);
#endif
                }

                if (p_data->cmplt.stored_ltk_cmpl) {
                    /* Not the procedure that armed p_callback. When this LE
                       encryption armed it, btm_ble_link_encrypted() delivers
                       the callback and resubmits from there. That path runs
                       only if p_callback is set. Peer-started encryption, and
                       a NULL callback, still have to resubmit here. */
                    if (!le_enc_armed || p_dev_rec->p_callback == NULL) {
                        btm_sec_check_pending_reqs();
                    }
                } else {
                    btm_sec_dev_rec_cback_event(p_dev_rec, res, TRUE);
                }
            }
            break;

        default:
            BTM_TRACE_DEBUG ("unknown event = %d", event);
            break;


        }
    }

    if (event == SMP_SC_LOC_OOB_DATA_UP_EVT) {
        tBTM_LE_EVT_DATA evt_data;
        memcpy(&evt_data.local_oob_data, &p_data->loc_oob_data, sizeof(tSMP_LOC_OOB_DATA));
        if (btm_cb.api.p_le_callback) {
            (*btm_cb.api.p_le_callback)(event, bd_addr, &evt_data);
        }
    }

    return 0;
}
#endif   ///SMP_INCLUDED == TRUE


/*******************************************************************************
**
** Function         BTM_BleDataSignature
**
** Description      This function is called to sign the data using AES128 CMAC
**                  algorithm.
**
** Parameter        bd_addr: target device the data to be signed for.
**                  p_text: singing data
**                  len: length of the data to be signed.
**                  signature: output parameter where data signature is going to
**                             be stored.
**
** Returns          TRUE if signing successful, otherwise FALSE.
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
BOOLEAN BTM_BleDataSignature (BD_ADDR bd_addr, UINT8 *p_text, UINT16 len,
                              BLE_SIGNATURE signature)
{
    tBTM_SEC_DEV_REC *p_rec = btm_find_dev (bd_addr);

    BTM_TRACE_DEBUG ("%s", __func__);
#endif  ///SMP_INCLUDED == TRUE
    BOOLEAN ret = FALSE;
#if (SMP_INCLUDED == TRUE)
    if (p_rec == NULL) {
        BTM_TRACE_ERROR("%s-data signing can not be done from unknown device", __func__);
    } else {
        UINT8 *p_mac = (UINT8 *)signature;
        UINT8 *p_buf, *pp;
        if ((p_buf = (UINT8 *)osi_malloc((UINT16)(len + 4))) != NULL) {
            BTM_TRACE_DEBUG("%s-Start to generate Local CSRK", __func__);
            pp = p_buf;
            /* prepare plain text */
            if (p_text) {
                memcpy(p_buf, p_text, len);
                pp = (p_buf + len);
            }

            UINT32_TO_STREAM(pp, p_rec->ble.keys.local_counter);
            UINT32_TO_STREAM(p_mac, p_rec->ble.keys.local_counter);

            if ((ret = aes_cipher_msg_auth_code(p_rec->ble.keys.lcsrk, p_buf, (UINT16)(len + 4),
                                                BTM_CMAC_TLEN_SIZE, p_mac)) == TRUE) {
                btm_ble_increment_sign_ctr(bd_addr, TRUE);
            }

            BTM_TRACE_DEBUG("%s p_mac = %p", __func__, p_mac);
            BTM_TRACE_DEBUG("p_mac[0] = 0x%02x p_mac[1] = 0x%02x p_mac[2] = 0x%02x p_mac[3] = 0x%02x",
                            *p_mac, *(p_mac + 1), *(p_mac + 2), *(p_mac + 3));
            BTM_TRACE_DEBUG("p_mac[4] = 0x%02x p_mac[5] = 0x%02x p_mac[6] = 0x%02x p_mac[7] = 0x%02x",
                            *(p_mac + 4), *(p_mac + 5), *(p_mac + 6), *(p_mac + 7));
            osi_free(p_buf);
        }
    }
    return ret;
}

/*******************************************************************************
**
** Function         BTM_BleVerifySignature
**
** Description      This function is called to verify the data signature
**
** Parameter        bd_addr: target device the data to be signed for.
**                  p_orig:  original data before signature.
**                  len: length of the signing data
**                  counter: counter used when doing data signing
**                  p_comp: signature to be compared against.

** Returns          TRUE if signature verified correctly; otherwise FALSE.
**
*******************************************************************************/
BOOLEAN BTM_BleVerifySignature (BD_ADDR bd_addr, UINT8 *p_orig, UINT16 len, UINT32 counter,
                                UINT8 *p_comp)
{
    BOOLEAN verified = FALSE;
    tBTM_SEC_DEV_REC *p_rec = btm_find_dev (bd_addr);
    UINT8 p_mac[BTM_CMAC_TLEN_SIZE];

    if (p_rec == NULL || !(p_rec->ble.key_type & BTM_LE_KEY_PCSRK)) {
        BTM_TRACE_ERROR("can not verify signature for unknown device");
    } else if (counter < p_rec->ble.keys.counter) {
        BTM_TRACE_ERROR("signature received with out dated sign counter");
    } else if (p_orig == NULL) {
        BTM_TRACE_ERROR("No signature to verify");
    } else {
        BTM_TRACE_DEBUG ("%s rcv_cnt=%d >= expected_cnt=%d", __func__, counter,
                         p_rec->ble.keys.counter);

        if (aes_cipher_msg_auth_code(p_rec->ble.keys.pcsrk, p_orig, len, BTM_CMAC_TLEN_SIZE, p_mac)) {
            if (memcmp(p_mac, p_comp, BTM_CMAC_TLEN_SIZE) == 0) {
                btm_ble_increment_sign_ctr(bd_addr, FALSE);
                verified = TRUE;
            }
        }
    }
    return verified;
}
#endif  /* SMP_INCLUDED */


/*******************************************************************************
**
** Function         BTM_GetLeSecurityState
**
** Description      This function is called to get security mode 1 flags and
**                  encryption key size for LE peer.
**
** Returns          BOOLEAN TRUE if LE device is found, FALSE otherwise.
**
*******************************************************************************/
BOOLEAN BTM_GetLeSecurityState (BD_ADDR bd_addr, UINT8 *p_le_dev_sec_flags, UINT8 *p_le_key_size)
{
#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE)
    tBTM_SEC_DEV_REC *p_dev_rec;
    UINT16 dev_rec_sec_flags;
#endif

    *p_le_dev_sec_flags = 0;
    *p_le_key_size = 0;

#if (BLE_INCLUDED == TRUE && SMP_INCLUDED == TRUE)
    if ((p_dev_rec = btm_find_dev (bd_addr)) == NULL) {
        BTM_TRACE_ERROR ("%s fails", __func__);
        return (FALSE);
    }

    if (p_dev_rec->ble_hci_handle == BTM_SEC_INVALID_HANDLE) {
        BTM_TRACE_ERROR ("%s-this is not LE device", __func__);
        return (FALSE);
    }

    dev_rec_sec_flags = p_dev_rec->sec_flags;

    if (dev_rec_sec_flags & BTM_SEC_LE_ENCRYPTED) {
        /* link is encrypted with LTK or STK */
        *p_le_key_size = p_dev_rec->enc_key_size;
        *p_le_dev_sec_flags |= BTM_SEC_LE_LINK_ENCRYPTED;

        *p_le_dev_sec_flags |= (dev_rec_sec_flags & BTM_SEC_LE_AUTHENTICATED)
                               ? BTM_SEC_LE_LINK_PAIRED_WITH_MITM      /* set auth LTK flag */
                               : BTM_SEC_LE_LINK_PAIRED_WITHOUT_MITM;  /* set unauth LTK flag */
    } else if (p_dev_rec->ble.key_type & BTM_LE_KEY_PENC) {
        /* link is unencrypted, still LTK is available */
        *p_le_key_size = p_dev_rec->ble.keys.key_size;

        *p_le_dev_sec_flags |= (dev_rec_sec_flags & BTM_SEC_LE_LINK_KEY_AUTHED)
                               ? BTM_SEC_LE_LINK_PAIRED_WITH_MITM      /* set auth LTK flag */
                               : BTM_SEC_LE_LINK_PAIRED_WITHOUT_MITM;  /* set unauth LTK flag */
    }

    BTM_TRACE_DEBUG ("%s - le_dev_sec_flags: 0x%02x, le_key_size: %d",
                     __func__, *p_le_dev_sec_flags, *p_le_key_size);

    return TRUE;
#else
    return FALSE;
#endif
}

/*******************************************************************************
**
** Function         BTM_BleSecurityProcedureIsRunning
**
** Description      This function indicates if LE security procedure is
**                  currently running with the peer.
**
** Returns          BOOLEAN TRUE if security procedure is running, FALSE otherwise.
**
*******************************************************************************/
BOOLEAN BTM_BleSecurityProcedureIsRunning(BD_ADDR bd_addr)
{
#if (BLE_INCLUDED == TRUE)
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev (bd_addr);

    if (p_dev_rec == NULL) {
        BTM_TRACE_ERROR ("%s device with BDA: %08x%04x is not found",
                         __func__, (bd_addr[0] << 24) + (bd_addr[1] << 16) + (bd_addr[2] << 8) + bd_addr[3],
                         (bd_addr[4] << 8) + bd_addr[5]);
        return FALSE;
    }

    return (p_dev_rec->sec_state == BTM_SEC_STATE_ENCRYPTING ||
            p_dev_rec->sec_state == BTM_SEC_STATE_AUTHENTICATING);
#else
    return FALSE;
#endif
}

/*******************************************************************************
**
** Function         BTM_BleGetSupportedKeySize
**
** Description      This function gets the maximum encryption key size in bytes
**                  the local device can support.
**                  record.
**
** Returns          the key size or 0 if the size can't be retrieved.
**
*******************************************************************************/
extern UINT8 BTM_BleGetSupportedKeySize (BD_ADDR bd_addr)
{
#ifndef L2CAP_LE_COC_INCLUDED
#define L2CAP_LE_COC_INCLUDED   FALSE
#endif
#if ((BLE_INCLUDED == TRUE) && (L2CAP_LE_COC_INCLUDED == TRUE))
    tBTM_SEC_DEV_REC *p_dev_rec = btm_find_dev (bd_addr);
    tBTM_LE_IO_REQ dev_io_cfg;
    UINT8 callback_rc;

    if (!p_dev_rec) {
        BTM_TRACE_ERROR ("%s device with BDA: %08x%04x is not found",
                         __func__, (bd_addr[0] << 24) + (bd_addr[1] << 16) + (bd_addr[2] << 8) + bd_addr[3],
                         (bd_addr[4] << 8) + bd_addr[5]);
        return 0;
    }

    if (btm_cb.api.p_le_callback == NULL) {
        BTM_TRACE_ERROR ("%s can't access supported key size", __func__);
        return 0;
    }

    callback_rc = (*btm_cb.api.p_le_callback) (BTM_LE_IO_REQ_EVT, p_dev_rec->bd_addr,
                  (tBTM_LE_EVT_DATA *) &dev_io_cfg);

    if (callback_rc != BTM_SUCCESS) {
        BTM_TRACE_ERROR ("%s can't access supported key size", __func__);
        return 0;
    }

    BTM_TRACE_DEBUG ("%s device supports key size = %d", __func__, dev_io_cfg.max_key_size);
    return (dev_io_cfg.max_key_size);
#else
    return 0;
#endif
}

/*******************************************************************************
**  Utility functions for LE device IR/ER generation
*******************************************************************************/
/*******************************************************************************
**
** Function         btm_notify_new_key
**
** Description      This function is to notify application new keys have been
**                  generated.
**
** Returns          void
**
*******************************************************************************/
#if (SMP_INCLUDED == TRUE)
static void btm_notify_new_key(UINT8 key_type)
{
    tBTM_BLE_LOCAL_KEYS *p_locak_keys = NULL;

    BTM_TRACE_DEBUG ("btm_notify_new_key key_type=%d", key_type);

    if (btm_cb.api.p_le_key_callback) {
        switch (key_type) {
        case BTM_BLE_KEY_TYPE_ID:
            BTM_TRACE_DEBUG ("BTM_BLE_KEY_TYPE_ID");
            p_locak_keys = (tBTM_BLE_LOCAL_KEYS *)&btm_cb.devcb.id_keys;
            break;

        case BTM_BLE_KEY_TYPE_ER:
            BTM_TRACE_DEBUG ("BTM_BLE_KEY_TYPE_ER");
            p_locak_keys = (tBTM_BLE_LOCAL_KEYS *)&btm_cb.devcb.ble_encryption_key_value;
            break;

        default:
            BTM_TRACE_ERROR("unknown key type: %d", key_type);
            break;
        }
        if (p_locak_keys != NULL) {
            (*btm_cb.api.p_le_key_callback) (key_type, p_locak_keys);
        }
    }
}

/*******************************************************************************
**
** Function         btm_ble_process_er2
**
** Description      This function is called when ER is generated, store it in
**                  local control block.
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_process_er2(tBTM_RAND_ENC *p)
{
    BTM_TRACE_DEBUG ("btm_ble_process_er2");

    if (p && p->opcode == HCI_BLE_RAND) {
        memcpy(&btm_cb.devcb.ble_encryption_key_value[8], p->param_buf, BT_OCTET8_LEN);
        btm_notify_new_key(BTM_BLE_KEY_TYPE_ER);
    } else {
        BTM_TRACE_ERROR("Generating ER2 exception.");
        memset(&btm_cb.devcb.ble_encryption_key_value, 0, sizeof(BT_OCTET16));
    }
}

/*******************************************************************************
**
** Function         btm_ble_process_er
**
** Description      This function is called when ER is generated, store it in
**                  local control block.
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_process_er(tBTM_RAND_ENC *p)
{
    BTM_TRACE_DEBUG ("btm_ble_process_er");

    if (p && p->opcode == HCI_BLE_RAND) {
        memcpy(&btm_cb.devcb.ble_encryption_key_value[0], p->param_buf, BT_OCTET8_LEN);

        if (!btsnd_hcic_ble_rand((void *)btm_ble_process_er2)) {
            memset(&btm_cb.devcb.ble_encryption_key_value, 0, sizeof(BT_OCTET16));
            BTM_TRACE_ERROR("Generating ER2 failed.");
        }
    } else {
        BTM_TRACE_ERROR("Generating ER1 exception.");
    }
}

/*******************************************************************************
**
** Function         btm_ble_process_irk
**
** Description      This function is called when IRK is generated, store it in
**                  local control block.
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_process_irk(tSMP_ENC *p)
{
    BTM_TRACE_DEBUG ("btm_ble_process_irk");
    if (p && p->opcode == HCI_BLE_ENCRYPT) {
        memcpy(btm_cb.devcb.id_keys.irk, p->param_buf, BT_OCTET16_LEN);
        btm_notify_new_key(BTM_BLE_KEY_TYPE_ID);

#if (CONTROLLER_RPA_LIST_ENABLE == TRUE)
        btm_ble_add_default_entry_to_resolving_list();
#endif

#if (BLE_PRIVACY_SPT == TRUE) && (CONTROLLER_RPA_LIST_ENABLE == FALSE)
        /* if privacy is enabled, new RPA should be calculated */
        if (btm_cb.ble_ctr_cb.privacy_mode != BTM_PRIVACY_NONE) {
            btm_gen_resolvable_private_addr((void *)btm_gen_resolve_paddr_low);
        }
#endif
    } else {
        BTM_TRACE_ERROR("Generating IRK exception.");
    }

    /* proceed generate ER */
    if (!btsnd_hcic_ble_rand((void *)btm_ble_process_er)) {
        BTM_TRACE_ERROR("Generating ER failed.");
    }
}


/*******************************************************************************
**
** Function         btm_ble_process_dhk
**
** Description      This function is called when DHK is calculated, store it in
**                  local control block, and proceed to generate ER, a 128-bits
**                  random number.
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_process_dhk(tSMP_ENC *p)
{
    UINT8 btm_ble_irk_pt = 0x01;
    tSMP_ENC output;

    BTM_TRACE_DEBUG ("btm_ble_process_dhk");

    if (p && p->opcode == HCI_BLE_ENCRYPT) {
        memcpy(btm_cb.devcb.id_keys.dhk, p->param_buf, BT_OCTET16_LEN);
        BTM_TRACE_DEBUG("BLE DHK generated.");

        /* IRK = D1(IR, 1) */
        if (!SMP_Encrypt(btm_cb.devcb.id_keys.ir, BT_OCTET16_LEN, &btm_ble_irk_pt,
                         1,   &output)) {
            /* reset all identity root related key */
            memset(&btm_cb.devcb.id_keys, 0, sizeof(tBTM_BLE_LOCAL_ID_KEYS));
        } else {
            btm_ble_process_irk(&output);
        }
    } else {
        /* reset all identity root related key */
        memset(&btm_cb.devcb.id_keys, 0, sizeof(tBTM_BLE_LOCAL_ID_KEYS));
    }
}

/*******************************************************************************
**
** Function         btm_ble_process_ir2
**
** Description      This function is called when IR is generated, proceed to calculate
**                  DHK = Eir({0x03, 0, 0 ...})
**
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_process_ir2(tBTM_RAND_ENC *p)
{
    UINT8 btm_ble_dhk_pt = 0x03;
    tSMP_ENC output;

    BTM_TRACE_DEBUG ("btm_ble_process_ir2");

    if (p && p->opcode == HCI_BLE_RAND) {
        /* remembering in control block */
        memcpy(&btm_cb.devcb.id_keys.ir[8], p->param_buf, BT_OCTET8_LEN);
        /* generate DHK= Eir({0x03, 0x00, 0x00 ...}) */


        SMP_Encrypt(btm_cb.devcb.id_keys.ir, BT_OCTET16_LEN, &btm_ble_dhk_pt,
                    1, &output);
        btm_ble_process_dhk(&output);

        BTM_TRACE_DEBUG("BLE IR generated.");
    } else {
        memset(&btm_cb.devcb.id_keys, 0, sizeof(tBTM_BLE_LOCAL_ID_KEYS));
    }
}

/*******************************************************************************
**
** Function         btm_ble_process_ir
**
** Description      This function is called when IR is generated, proceed to calculate
**                  DHK = Eir({0x02, 0, 0 ...})
**
**
** Returns          void
**
*******************************************************************************/
static void btm_ble_process_ir(tBTM_RAND_ENC *p)
{
    BTM_TRACE_DEBUG ("btm_ble_process_ir");

    if (p && p->opcode == HCI_BLE_RAND) {
        /* remembering in control block */
        memcpy(btm_cb.devcb.id_keys.ir, p->param_buf, BT_OCTET8_LEN);

        if (!btsnd_hcic_ble_rand((void *)btm_ble_process_ir2)) {
            BTM_TRACE_ERROR("Generating IR2 failed.");
            memset(&btm_cb.devcb.id_keys, 0, sizeof(tBTM_BLE_LOCAL_ID_KEYS));
        }
    }
}

/*******************************************************************************
**
** Function         btm_ble_reset_id
**
** Description      This function is called to reset LE device identity.
**
** Returns          void
**
*******************************************************************************/
void btm_ble_reset_id( void )
{
    BTM_TRACE_DEBUG ("btm_ble_reset_id");

    /* regenrate Identity Root*/
    if (!btsnd_hcic_ble_rand((void *)btm_ble_process_ir)) {
        BTM_TRACE_DEBUG("Generating IR failed.");
    }
}
#endif  ///SMP_INCLUDED == TRUE

#if BTM_BLE_CONFORMANCE_TESTING == TRUE
/*******************************************************************************
**
** Function         btm_ble_set_no_disc_if_pair_fail
**
** Description      This function indicates that whether no disconnect of the ACL
**                  should be used if pairing failed
**
** Returns          void
**
*******************************************************************************/
void btm_ble_set_no_disc_if_pair_fail(BOOLEAN disable_disc )
{
    BTM_TRACE_DEBUG ("btm_ble_set_disc_enable_if_pair_fail disable_disc=%d", disable_disc);
    btm_cb.devcb.no_disc_if_pair_fail = disable_disc;
}

/*******************************************************************************
**
** Function         btm_ble_set_test_mac_value
**
** Description      This function set test MAC value
**
** Returns          void
**
*******************************************************************************/
void btm_ble_set_test_mac_value(BOOLEAN enable, UINT8 *p_test_mac_val )
{
    BTM_TRACE_DEBUG ("btm_ble_set_test_mac_value enable=%d", enable);
    btm_cb.devcb.enable_test_mac_val = enable;
    memcpy(btm_cb.devcb.test_mac, p_test_mac_val, BT_OCTET8_LEN);
}

/*******************************************************************************
**
** Function         btm_ble_set_test_local_sign_cntr_value
**
** Description      This function set test local sign counter value
**
** Returns          void
**
*******************************************************************************/
void btm_ble_set_test_local_sign_cntr_value(BOOLEAN enable, UINT32 test_local_sign_cntr )
{
    BTM_TRACE_DEBUG ("btm_ble_set_test_local_sign_cntr_value enable=%d local_sign_cntr=%d",
                     enable, test_local_sign_cntr);
    btm_cb.devcb.enable_test_local_sign_cntr = enable;
    btm_cb.devcb.test_local_sign_cntr =  test_local_sign_cntr;
}

/*******************************************************************************
**
** Function         btm_set_random_address
**
** Description      This function set a random address to local controller.
**
** Returns          void
**
*******************************************************************************/
void btm_set_random_address(BD_ADDR random_bda)
{
    tBTM_LE_RANDOM_CB *p_cb = &btm_cb.ble_ctr_cb.addr_mgnt_cb;
    BOOLEAN     adv_mode = btm_cb.ble_ctr_cb.inq_var.adv_mode ;

    BTM_TRACE_DEBUG ("btm_set_random_address");

    if (adv_mode  == BTM_BLE_ADV_ENABLE) {
        btsnd_hcic_ble_set_adv_enable (BTM_BLE_ADV_DISABLE);
    }

    memcpy(p_cb->private_addr, random_bda, BD_ADDR_LEN);
    btsnd_hcic_ble_set_random_addr(p_cb->private_addr);

    if (adv_mode  == BTM_BLE_ADV_ENABLE) {
        btsnd_hcic_ble_set_adv_enable (BTM_BLE_ADV_ENABLE);
    }


}

/*******************************************************************************
**
** Function         btm_ble_set_keep_rfu_in_auth_req
**
** Description      This function indicates if RFU bits have to be kept as is
**                  (by default they have to be set to 0 by the sender).
**
** Returns          void
**
*******************************************************************************/
void btm_ble_set_keep_rfu_in_auth_req(BOOLEAN keep_rfu)
{
    BTM_TRACE_DEBUG ("btm_ble_set_keep_rfu_in_auth_req keep_rfus=%d", keep_rfu);
    btm_cb.devcb.keep_rfu_in_auth_req = keep_rfu;
}

#endif /* BTM_BLE_CONFORMANCE_TESTING */

/*******************************************************************************
**
** Function         btm_get_current_conn_params
**
** Description      This function is called to get current connection parameters
**                  information of the device
**
** Returns          TRUE if the information is geted, else FALSE
**
*******************************************************************************/

BOOLEAN btm_get_current_conn_params(BD_ADDR bda, UINT16 *interval, UINT16 *latency, UINT16 *timeout)
{
    if( (interval == NULL) || (latency == NULL) || (timeout == NULL) ) {
        BTM_TRACE_ERROR("%s invalid parameters ", __func__);
        return FALSE;
    }

    tL2C_LCB *p_lcb = l2cu_find_lcb_by_bd_addr(bda, BT_TRANSPORT_LE);
    if(p_lcb != NULL) {
         (*interval) = p_lcb->current_used_conn_interval;
         (*latency) = p_lcb->current_used_conn_latency;
         (*timeout) = p_lcb->current_used_conn_timeout;
        return TRUE;
    }
    BTM_TRACE_WARNING("%s Device is not connected", __func__);

    return FALSE;
}

uint8_t btm_ble_adv_active_count(void)
{
    uint8_t count = 0;
    tBTM_BLE_INQ_CB *p_cb = &btm_cb.ble_ctr_cb.inq_var;

    if (p_cb->state & BTM_BLE_ADVERTISING) {
        count++;
    }

    return count;
}

uint8_t btm_ble_scan_active_count(void)
{
    uint8_t count = 0;
    tBTM_BLE_INQ_CB *p_cb = &btm_cb.ble_ctr_cb.inq_var;

    if (p_cb->state & BTM_BLE_SCANNING) {
        count++;
    }

    return count;
}

#if (BLE_INCLUDED == TRUE)
#if (SMP_INCLUDED == TRUE)
extern bool btc_config_has_section(const char *section);
#endif

uint8_t btm_ble_sec_dev_record_count(void)
{
    tBTM_SEC_DEV_REC *p_dev_rec = NULL;
    list_node_t *p_node = NULL;
    uint8_t count = 0;

    for (p_node = list_begin(btm_cb.p_sec_dev_rec_list); p_node; p_node = list_next(p_node)) {
        p_dev_rec = list_node(p_node);
#if (SMP_INCLUDED == TRUE)
        if (p_dev_rec && (p_dev_rec->sec_flags & BTM_SEC_IN_USE) && (p_dev_rec->ble.key_type != BTM_LE_KEY_NONE)) {
#else
        if (p_dev_rec && (p_dev_rec->sec_flags & BTM_SEC_IN_USE)) {
#endif
#if (SMP_INCLUDED == TRUE)
            /* Check if device exists in NVS */
            char bdstr[18] = {0};
            bdaddr_to_string((bt_bdaddr_t *)p_dev_rec->bd_addr, bdstr, sizeof(bdstr));

            BTM_TRACE_WARNING("%s device #%d: "MACSTR", key_type=0x%02x (PENC:%d PID:%d PCSRK:%d LENC:%d LID:%d LCSRK:%d), in_nvs=%d",
                            __func__,
                            count,
                            MAC2STR(p_dev_rec->bd_addr),
                            p_dev_rec->ble.key_type,
                            (p_dev_rec->ble.key_type & BTM_LE_KEY_PENC) ? 1 : 0,
                            (p_dev_rec->ble.key_type & BTM_LE_KEY_PID) ? 1 : 0,
                            (p_dev_rec->ble.key_type & BTM_LE_KEY_PCSRK) ? 1 : 0,
                            (p_dev_rec->ble.key_type & BTM_LE_KEY_LENC) ? 1 : 0,
                            (p_dev_rec->ble.key_type & BTM_LE_KEY_LID) ? 1 : 0,
                            (p_dev_rec->ble.key_type & BTM_LE_KEY_LCSRK) ? 1 : 0,
                            btc_config_has_section(bdstr));
#else
            BTM_TRACE_WARNING("%s device #%d: "MACSTR,
                            __func__,
                            count,
                            MAC2STR(p_dev_rec->bd_addr));
#endif
            count++;
        }
    }

    return count;
}

void btm_ble_clear_sec_dev_record(void)
{
    /* only used when connection is closed */
    if(btm_cb.p_sec_dev_rec_list) list_clear(btm_cb.p_sec_dev_rec_list);
}
#endif

#if (BLE_PRIVACY_SPT == TRUE)
uint8_t btm_ble_privacy_is_enabled(void)
{
    tBTM_BLE_CB *p_cb = &btm_cb.ble_ctr_cb;
    return (p_cb->privacy_mode != BTM_PRIVACY_NONE);
}
#endif

#endif /* BLE_INCLUDED */
