/*
 * Local (non-3GPP) per-UE UPF preference for SMF, used by the testbed
 * orchestrator to steer one PDU session to a given UPF.
 *
 * A preference is keyed by SUPI, DNN and S-NSSAI and outlives the PDU
 * session it applies to, so it also drives the re-selection that happens
 * when the UE re-establishes the session after a release with 5GSM cause
 * #39 (reactivation requested). It is used both for the initial placement
 * and for relocation.
 *
 * HTTP/2 (h2c) on the SMF SBI server:
 *   PUT    /nsmf-upfpref/v1/preferences/{prefId}
 *          {"supi","dnn","snssai":{"sst","sd"},"upf","validitySec","relocate"}
 *   GET    /nsmf-upfpref/v1/preferences[/{prefId}]
 *   DELETE /nsmf-upfpref/v1/preferences/{prefId}
 *
 * This file is part of Open5GS (AGPL-3.0-or-later).
 */

#ifndef SMF_UPF_PREF_H
#define SMF_UPF_PREF_H

#include "context.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SMF_UPF_PREF_SERVICE_NAME "nsmf-upfpref"
#define SMF_UPF_PREF_RESOURCE_NAME "preferences"

void smf_upf_pref_init(void);
void smf_upf_pref_final(void);

/* Returns the associated PFCP node preferred for this session, or NULL. */
ogs_pfcp_node_t *smf_upf_pref_select(smf_sess_t *sess);

void smf_upf_pref_handle_request(ogs_sbi_stream_t *stream,
        ogs_sbi_message_t *message, ogs_sbi_request_t *request);

#ifdef __cplusplus
}
#endif

#endif /* SMF_UPF_PREF_H */
