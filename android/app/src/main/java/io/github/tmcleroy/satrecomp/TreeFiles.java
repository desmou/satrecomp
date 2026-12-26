// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
package io.github.tmcleroy.satrecomp;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.util.Log;

import java.util.ArrayList;
import java.util.List;

// A folder the player chose with the system's picker (ACTION_OPEN_DOCUMENT_TREE, LauncherActivity.pickFolder), read
// through its content:// URI: the files in it, and a descriptor for one to read (port/content.h calls these from the
// game's native code, through the game's activity). The right to read the tree was kept when it was chosen.
final class TreeFiles {
    private TreeFiles() {}

    // The tree's files and folders, a line each: "<depth>\t<name>\t<directory: 1 or 0>\t<document URI>", folders
    // before their files, down to `depth` folders (0: only the tree's own)
    static String[] list(Context context, String tree, int depth) {
        List<String> lines = new ArrayList<>();
        try {
            Uri root = Uri.parse(tree);
            String id = DocumentsContract.getTreeDocumentId(root);
            walk(context, root, id, 0, depth, lines);
        } catch (Exception e) {
            Log.w("satrecomp", "cannot list " + tree + ": " + e);
        }
        return lines.toArray(new String[0]);
    }

    private static void walk(Context context, Uri root, String id, int level, int depth, List<String> lines) {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(root, id);
        List<String[]> folders = new ArrayList<>();
        try (Cursor cursor = context.getContentResolver().query(children, new String[] {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            while (cursor != null && cursor.moveToNext()) {
                String childId = cursor.getString(0), name = cursor.getString(1), mime = cursor.getString(2);
                boolean directory = DocumentsContract.Document.MIME_TYPE_DIR.equals(mime);
                String document = DocumentsContract.buildDocumentUriUsingTree(root, childId).toString();
                lines.add(level + "\t" + name.replace('\t', ' ').replace('\n', ' ') + "\t" + (directory ? 1 : 0) + "\t" + document);
                if (directory) {
                    folders.add(new String[] {childId});
                }
            }
        } catch (Exception e) {
            Log.w("satrecomp", "cannot list " + children + ": " + e);
        }
        if (level < depth) {
            for (String[] folder : folders) {
                walk(context, root, folder[0], level + 1, depth, lines);
            }
        }
    }

    // A descriptor to read the document from, its ownership handed over (the native side closes it): -1 if it cannot
    // be opened
    static int open(Context context, String document) {
        try (ParcelFileDescriptor fd = context.getContentResolver().openFileDescriptor(Uri.parse(document), "r")) {
            return fd == null ? -1 : fd.detachFd();
        } catch (Exception e) {
            Log.w("satrecomp", "cannot open " + document + ": " + e);
            return -1;
        }
    }
}
