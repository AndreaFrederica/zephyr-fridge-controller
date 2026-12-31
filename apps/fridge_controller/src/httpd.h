/* SPDX-License-Identifier: MIT
 *
 * HTTP dashboard and REST API.
 */

#ifndef HTTPD_H_
#define HTTPD_H_

void httpd_start(void);
bool httpd_is_listening(void);
int httpd_last_error(void);

#endif /* HTTPD_H_ */