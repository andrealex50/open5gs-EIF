/*
 * Local (non-3GPP) per-UE UPF preference for SMF. See upf-pref.h.
 *
 * This file is part of Open5GS (AGPL-3.0-or-later).
 */

#include "upf-pref.h"
#include "smf-sm.h"
#include "local-path.h"

#define DEFAULT_VALIDITY_SEC 3600

typedef struct smf_upf_pref_s {
    ogs_lnode_t lnode;

    char *id;
    char *supi;
    char *dnn;
    ogs_s_nssai_t s_nssai;
    char *upf;                  /* UPF PFCP address, as configured in SMF */

    ogs_time_t created;
    ogs_time_t updated;
    ogs_time_t expires;         /* 0: no expiry */
    uint32_t generation;        /* +1 on every change of the target */

    uint32_t selections;        /* times used at UPF selection */
    ogs_time_t last_selected;
    char last_selected_upf[OGS_ADDRSTRLEN];

    uint32_t releases;          /* cause #39 releases triggered */
    ogs_time_t last_release;
    ogs_pool_id_t release_sess_id;  /* session being released, if any */
} smf_upf_pref_t;

static OGS_LIST(pref_list);

static void pref_free(smf_upf_pref_t *pref)
{
    ogs_list_remove(&pref_list, pref);
    ogs_free(pref->id);
    ogs_free(pref->supi);
    ogs_free(pref->dnn);
    ogs_free(pref->upf);
    ogs_free(pref);
}

static void purge_expired(void)
{
    smf_upf_pref_t *pref = NULL, *next = NULL;
    ogs_time_t now = ogs_time_now();

    ogs_list_for_each_safe(&pref_list, next, pref) {
        if (pref->expires && pref->expires <= now) {
            ogs_info("[upf-pref] %s expired", pref->id);
            pref_free(pref);
        }
    }
}

void smf_upf_pref_init(void)
{
    ogs_list_init(&pref_list);
}

void smf_upf_pref_final(void)
{
    smf_upf_pref_t *pref = NULL, *next = NULL;
    ogs_list_for_each_safe(&pref_list, next, pref)
        pref_free(pref);
}

static bool snssai_equal(const ogs_s_nssai_t *a, const ogs_s_nssai_t *b)
{
    return a->sst == b->sst && a->sd.v == b->sd.v;
}

/* IP address of the node, without port (static buffer, use at once). */
static const char *node_addr(ogs_pfcp_node_t *node)
{
    static char buf[OGS_ADDRSTRLEN];
    if (!node || !node->addr_list)
        return NULL;
    return OGS_ADDR(node->addr_list, buf);
}

static ogs_pfcp_node_t *find_node(const char *upf, bool *associated)
{
    ogs_pfcp_node_t *node = NULL;
    const char *addr = NULL;

    ogs_list_for_each(&ogs_pfcp_self()->pfcp_peer_list, node) {
        addr = node_addr(node);
        if (addr && strcmp(addr, upf) == 0) {
            if (associated)
                *associated = OGS_FSM_CHECK(
                        &node->sm, smf_pfcp_state_associated);
            return node;
        }
    }
    return NULL;
}

static smf_upf_pref_t *find_pref_by_id(const char *id)
{
    smf_upf_pref_t *pref = NULL;
    ogs_list_for_each(&pref_list, pref)
        if (strcmp(pref->id, id) == 0) return pref;
    return NULL;
}

static smf_upf_pref_t *find_pref_by_key(const char *supi, const char *dnn,
        const ogs_s_nssai_t *s_nssai)
{
    smf_upf_pref_t *pref = NULL;
    ogs_list_for_each(&pref_list, pref) {
        if (strcmp(pref->supi, supi) == 0 &&
            ogs_strcasecmp(pref->dnn, dnn) == 0 &&
            snssai_equal(&pref->s_nssai, s_nssai))
            return pref;
    }
    return NULL;
}

static smf_sess_t *find_sess(const char *supi, const char *dnn,
        const ogs_s_nssai_t *s_nssai)
{
    smf_ue_t *smf_ue = NULL;
    smf_sess_t *sess = NULL;

    smf_ue = smf_ue_find_by_supi((char *)supi);
    if (!smf_ue)
        return NULL;

    ogs_list_for_each(&smf_ue->sess_list, sess) {
        if (sess->session.name &&
            ogs_strcasecmp(sess->session.name, dnn) == 0 &&
            snssai_equal(&sess->s_nssai, s_nssai))
            return sess;
    }
    return NULL;
}

ogs_pfcp_node_t *smf_upf_pref_select(smf_sess_t *sess)
{
    smf_ue_t *smf_ue = NULL;
    smf_upf_pref_t *pref = NULL;
    ogs_pfcp_node_t *node = NULL;
    bool associated = false;

    ogs_assert(sess);
    if (ogs_list_count(&pref_list) == 0)
        return NULL;

    purge_expired();

    smf_ue = smf_ue_find_by_id(sess->smf_ue_id);
    if (!smf_ue || !smf_ue->supi || !sess->session.name)
        return NULL;

    pref = find_pref_by_key(smf_ue->supi, sess->session.name, &sess->s_nssai);
    if (!pref)
        return NULL;

    node = find_node(pref->upf, &associated);
    if (!node || !associated) {
        ogs_warn("[upf-pref] %s: UPF %s not associated, "
                "falling back to default selection", pref->id, pref->upf);
        return NULL;
    }

    pref->selections++;
    pref->last_selected = ogs_time_now();
    ogs_cpystrn(pref->last_selected_upf, pref->upf,
            sizeof(pref->last_selected_upf));
    pref->release_sess_id = OGS_INVALID_POOL_ID;
    ogs_info("[upf-pref] %s: [%s:%s] -> UPF %s",
            pref->id, smf_ue->supi, sess->session.name, pref->upf);
    return node;
}

/* ------------------------------------------------------------------ */

static void add_time(cJSON *o, const char *name, ogs_time_t t)
{
    char *s = NULL;
    if (!t) {
        cJSON_AddNullToObject(o, name);
        return;
    }
    s = ogs_sbi_gmtime_string(t);
    cJSON_AddStringToObject(o, name, s ? s : "");
    if (s) ogs_free(s);
}

static cJSON *sess_to_json(smf_sess_t *sess)
{
    cJSON *o = NULL;
    const char *addr = NULL;
    char *ip = NULL;

    if (!sess)
        return cJSON_CreateNull();

    o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "psi", sess->psi);
    addr = node_addr(sess->pfcp_node);
    if (addr)
        cJSON_AddStringToObject(o, "upf", addr);
    else
        cJSON_AddNullToObject(o, "upf");
    if (sess->ipv4) {
        ip = ogs_ipv4_to_string(sess->ipv4->addr[0]);
        cJSON_AddStringToObject(o, "ueIpv4", ip ? ip : "");
        if (ip) ogs_free(ip);
    }
    cJSON_AddBoolToObject(o, "operational",
            OGS_FSM_CHECK(&sess->sm, smf_gsm_state_operational));
    return o;
}

static cJSON *pref_to_json(smf_upf_pref_t *pref)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *snssai = cJSON_CreateObject();
    bool associated = false;

    cJSON_AddStringToObject(o, "prefId", pref->id);
    cJSON_AddStringToObject(o, "supi", pref->supi);
    cJSON_AddStringToObject(o, "dnn", pref->dnn);
    cJSON_AddNumberToObject(snssai, "sst", pref->s_nssai.sst);
    if (pref->s_nssai.sd.v != OGS_S_NSSAI_NO_SD_VALUE) {
        char *sd = ogs_s_nssai_sd_to_string(pref->s_nssai.sd);
        cJSON_AddStringToObject(snssai, "sd", sd);
        ogs_free(sd);
    }
    cJSON_AddItemToObject(o, "snssai", snssai);
    cJSON_AddStringToObject(o, "upf", pref->upf);
    find_node(pref->upf, &associated);
    cJSON_AddBoolToObject(o, "upfAssociated", associated);
    cJSON_AddNumberToObject(o, "generation", pref->generation);
    add_time(o, "created", pref->created);
    add_time(o, "updated", pref->updated);
    add_time(o, "expires", pref->expires);
    cJSON_AddNumberToObject(o, "selections", pref->selections);
    add_time(o, "lastSelected", pref->last_selected);
    cJSON_AddNumberToObject(o, "releases", pref->releases);
    add_time(o, "lastRelease", pref->last_release);
    cJSON_AddItemToObject(o, "session",
            sess_to_json(find_sess(pref->supi, pref->dnn, &pref->s_nssai)));
    return o;
}

static void send_json(ogs_sbi_stream_t *stream, int status, cJSON *item)
{
    ogs_sbi_response_t *response = NULL;

    response = ogs_sbi_response_new();
    ogs_assert(response);
    response->status = status;
    ogs_sbi_header_set(response->http.headers,
            OGS_SBI_CONTENT_TYPE, OGS_SBI_CONTENT_JSON_TYPE);
    response->http.content = cJSON_PrintUnformatted(item);
    ogs_assert(response->http.content);
    response->http.content_length = strlen(response->http.content);
    cJSON_Delete(item);
    ogs_assert(true == ogs_sbi_server_send_response(stream, response));
}

static void send_problem(ogs_sbi_stream_t *stream,
        ogs_sbi_message_t *message, int status, const char *title,
        const char *detail)
{
    ogs_error("[upf-pref] %d %s %s", status, title, detail ? detail : "");
    ogs_assert(true == ogs_sbi_server_send_error(
                stream, status, message, title, detail, NULL));
}

static const char *json_string(cJSON *o, const char *name)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    return cJSON_IsString(v) && v->valuestring[0] ? v->valuestring : NULL;
}

static bool supi_allowed(const char *supi)
{
    const char *prefix = getenv("SMF_UPF_PREF_SUPI_PREFIX");
    if (!prefix || !prefix[0])
        return true;
    return strncmp(supi, prefix, strlen(prefix)) == 0;
}

static void handle_put(ogs_sbi_stream_t *stream, ogs_sbi_message_t *message,
        ogs_sbi_request_t *request, const char *id)
{
    cJSON *body = NULL, *snssai = NULL, *v = NULL, *resp = NULL;
    const char *supi, *dnn, *upf, *sd;
    ogs_s_nssai_t s_nssai;
    double validity = DEFAULT_VALIDITY_SEC;
    bool relocate = true, associated = false, created = false;
    bool changed = false;
    smf_upf_pref_t *pref = NULL, *other = NULL;
    smf_sess_t *sess = NULL;
    const char *action = "none";

    if (!request->http.content) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_BAD_REQUEST,
                "No body", NULL);
        return;
    }
    body = cJSON_Parse(request->http.content);
    if (!body) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_BAD_REQUEST,
                "Invalid JSON", NULL);
        return;
    }

    supi = json_string(body, "supi");
    dnn = json_string(body, "dnn");
    upf = json_string(body, "upf");
    snssai = cJSON_GetObjectItemCaseSensitive(body, "snssai");
    v = snssai ? cJSON_GetObjectItemCaseSensitive(snssai, "sst") : NULL;
    if (!supi || !dnn || !upf || !cJSON_IsNumber(v)) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_BAD_REQUEST,
                "Missing field", "supi, dnn, snssai.sst and upf required");
        goto end;
    }
    memset(&s_nssai, 0, sizeof(s_nssai));
    s_nssai.sst = (uint8_t)v->valuedouble;
    sd = json_string(snssai, "sd");
    s_nssai.sd.v = sd ? ogs_s_nssai_sd_from_string(sd).v :
        OGS_S_NSSAI_NO_SD_VALUE;

    v = cJSON_GetObjectItemCaseSensitive(body, "validitySec");
    if (cJSON_IsNumber(v))
        validity = v->valuedouble;
    v = cJSON_GetObjectItemCaseSensitive(body, "relocate");
    if (cJSON_IsBool(v))
        relocate = cJSON_IsTrue(v);

    if (!supi_allowed(supi)) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_FORBIDDEN,
                "SUPI not allowed", supi);
        goto end;
    }
    if (!find_node(upf, &associated)) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_NOT_FOUND,
                "Unknown UPF", upf);
        goto end;
    }
    if (!associated) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_CONFLICT,
                "UPF not associated", upf);
        goto end;
    }

    purge_expired();

    /* One preference per (SUPI, DNN, S-NSSAI): a new id replaces the old */
    other = find_pref_by_key(supi, dnn, &s_nssai);
    pref = find_pref_by_id(id);
    if (other && other != pref) {
        ogs_info("[upf-pref] %s replaces %s", id, other->id);
        pref_free(other);
    }

    if (!pref) {
        pref = ogs_calloc(1, sizeof(*pref));
        ogs_assert(pref);
        pref->id = ogs_strdup(id);
        pref->created = ogs_time_now();
        ogs_list_add(&pref_list, pref);
        created = true;
        changed = true;
    } else {
        changed = strcmp(pref->supi, supi) || ogs_strcasecmp(pref->dnn, dnn) ||
            !snssai_equal(&pref->s_nssai, &s_nssai) || strcmp(pref->upf, upf);
        if (changed) {
            ogs_free(pref->supi);
            ogs_free(pref->dnn);
            ogs_free(pref->upf);
        }
    }
    if (changed) {
        pref->supi = ogs_strdup(supi);
        pref->dnn = ogs_strdup(dnn);
        pref->s_nssai = s_nssai;
        pref->upf = ogs_strdup(upf);
        pref->generation++;
        pref->updated = ogs_time_now();
        pref->release_sess_id = OGS_INVALID_POOL_ID;
    }
    pref->expires = validity > 0 ?
        ogs_time_now() + (ogs_time_t)(validity * OGS_USEC_PER_SEC) : 0;

    if (relocate) {
        sess = find_sess(supi, dnn, &s_nssai);
        if (!sess) {
            action = "none_no_session";
        } else if (sess->pfcp_node &&
                node_addr(sess->pfcp_node) &&
                strcmp(node_addr(sess->pfcp_node), upf) == 0) {
            action = "none_already_on_target";
        } else if (pref->release_sess_id == sess->id) {
            action = "release_in_progress";
        } else if (!OGS_FSM_CHECK(&sess->sm, smf_gsm_state_operational)) {
            send_problem(stream, message, OGS_SBI_HTTP_STATUS_CONFLICT,
                    "Session not operational", supi);
            goto end;
        } else {
            pref->releases++;
            pref->last_release = ogs_time_now();
            pref->release_sess_id = sess->id;
            ogs_info("[upf-pref] %s: release [%s:%d] with cause #39 "
                    "(UPF %s -> %s)", id, supi, sess->psi,
                    node_addr(sess->pfcp_node), upf);
            smf_trigger_session_release(sess, NULL,
                    OGS_PFCP_DELETE_TRIGGER_SMF_RELOCATION);
            action = "release_39";
        }
    }

    resp = pref_to_json(pref);
    cJSON_AddStringToObject(resp, "action", action);
    cJSON_AddBoolToObject(resp, "changed", changed);
    send_json(stream, created ? OGS_SBI_HTTP_STATUS_CREATED :
            OGS_SBI_HTTP_STATUS_OK, resp);

end:
    cJSON_Delete(body);
}

void smf_upf_pref_handle_request(ogs_sbi_stream_t *stream,
        ogs_sbi_message_t *message, ogs_sbi_request_t *request)
{
    const char *id = message->h.resource.component[1];
    smf_upf_pref_t *pref = NULL;
    cJSON *list = NULL;

    ogs_assert(stream);
    ogs_assert(message);
    ogs_assert(request);

    if (!message->h.resource.component[0] ||
        strcmp(message->h.resource.component[0],
            SMF_UPF_PREF_RESOURCE_NAME) != 0) {
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_NOT_FOUND,
                "Unknown resource", message->h.resource.component[0]);
        return;
    }

    purge_expired();

    SWITCH(message->h.method)
    CASE(OGS_SBI_HTTP_METHOD_GET)
        if (!id) {
            list = cJSON_CreateArray();
            ogs_list_for_each(&pref_list, pref)
                cJSON_AddItemToArray(list, pref_to_json(pref));
            send_json(stream, OGS_SBI_HTTP_STATUS_OK, list);
        } else if ((pref = find_pref_by_id(id))) {
            send_json(stream, OGS_SBI_HTTP_STATUS_OK, pref_to_json(pref));
        } else {
            send_problem(stream, message, OGS_SBI_HTTP_STATUS_NOT_FOUND,
                    "Unknown preference", id);
        }
        break;
    CASE(OGS_SBI_HTTP_METHOD_PUT)
        if (!id) {
            send_problem(stream, message, OGS_SBI_HTTP_STATUS_BAD_REQUEST,
                    "Missing prefId", NULL);
            break;
        }
        handle_put(stream, message, request, id);
        break;
    CASE(OGS_SBI_HTTP_METHOD_DELETE)
        if (!id || !(pref = find_pref_by_id(id))) {
            send_problem(stream, message, OGS_SBI_HTTP_STATUS_NOT_FOUND,
                    "Unknown preference", id);
            break;
        }
        ogs_info("[upf-pref] %s deleted", id);
        pref_free(pref);
        ogs_assert(true == ogs_sbi_send_http_status_no_content(stream));
        break;
    DEFAULT
        send_problem(stream, message, OGS_SBI_HTTP_STATUS_METHOD_NOT_ALLOWED,
                "Method not allowed", message->h.method);
    END
}
