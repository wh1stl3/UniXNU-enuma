// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from UniXNU-upstream/scripts/appsync/Signing.h
#import <Foundation/Foundation.h>
BOOL ASValidateUserBundle(NSURL *url, BOOL (^validate)(NSError **), NSError **error);
