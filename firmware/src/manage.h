/**
 * this file is part of ninepin-ux; released under the terms of the Eclipse
 * Public License 2.0 (EPL-2.0), https://spdx.org/licenses/EPL-2.0
 *
 * managing the board over the network: its settings, pad profiles, a settings
 * file, the log, restarts and resets, the self-test, bluetooth pairing and
 * firmware updates, under /api/ninepin/ (doc/api.md).
 *
 * off unless the "Network management" setting is on, never in access point
 * mode. every request carries the board's api key ("X-Ninepin-Key: ..." or
 * "Authorization: Bearer ..."): the board makes it, its page and menu show it
 * and make a new one, and nothing here gives it out. it stands apart from
 * network control (kvmd_api.h) and from the page password.
 *
 * requests are checked in the network context and done by the main loop
 * (manage_task()), which answers once it has.
 */

#ifndef _MANAGE_H
#define _MANAGE_H

#include <stdbool.h>
#include <stddef.h>

#include "kvmd_api.h"
#include "settings_text.h"

#define MANAGE_PATH "/api/ninepin/"

/**
 * @brief Handle one request under MANAGE_PATH. Network context, lwip lock held.
 */
void manage_api_handle(kvmd_request_t const *req, kvmd_response_t *resp);

/**
 * @return 1 if the request carries the api key and management is on, 0 if it
 *         carries none, -1 if it is wrong, -2 if management is off here.
 *         Network context.
 */
int manage_authenticate(kvmd_request_t const *req);

/**
 * @brief Main loop: do what was asked for, make the key when management is
 *        switched on without one.
 */
void manage_task(void);

/**
 * @brief Make and store a new api key. Main loop.
 *
 * @return true if stored
 */
bool manage_key_new(void);

// what the page and the menu ask for (network context or main loop)
typedef enum {
    MANAGE_ASK_ON = 0,          // network management on (a key is made if there is none)
    MANAGE_ASK_OFF,
    MANAGE_ASK_NEW_KEY,
    MANAGE_ASK_RESET,           // the settings and profiles as new; name, network, passwords and key stay
    MANAGE_ASK_FACTORY,         // everything as new, bluetooth bonds too
} manage_ask_t;

/**
 * @return false if something asked for earlier is not done yet
 */
bool manage_ask(manage_ask_t what);

/**
 * @brief A settings file read by the page (settings_text_read() done on the
 *        staging area manage_staging() gives out): store it. Network context.
 *
 * @param keep  a new network stays even if it cannot be joined now
 * @return false if something asked for earlier is not done yet
 */
bool manage_restore(bool keep);

/**
 * @return where a settings file is read into before manage_restore(), NULL
 *         whilst something asked for earlier is not done yet
 */
settings_text_t *manage_staging(void);

/**
 * @return true from something being asked for until the main loop has done it
 */
bool manage_busy(void);

/**
 * @return how the last thing asked for went, in a line; "" before any
 */
char const *manage_result(void);

#endif // _MANAGE_H
