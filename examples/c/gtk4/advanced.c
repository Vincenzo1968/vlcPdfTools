/* GTK4 advanced example: encrypted PDFs (password popup), file/folder chooser, search options.
 *
 * Standalone build with the installed library:
 *   cc advanced.c $(pkg-config --cflags --libs gtk4 vlcpdftools) -o vlcpdftools-gtk4-advanced
 */
#include <gtk/gtk.h>
#include <string.h>

#include "vlcpdftools.h"

#if GLIB_CHECK_VERSION(2, 74, 0)
#define APP_FLAGS G_APPLICATION_DEFAULT_FLAGS
#else
#define APP_FLAGS G_APPLICATION_FLAGS_NONE
#endif

/* CSS provider: ask Pango to fall back to fonts that cover complex scripts
 * (Indic, Thai, Ethiopic, Arabic, ...). Without this, some combining marks
 * are rendered as dotted circles inside the monospace text view. */
static void ApplyTextViewFont(GtkWidget *textView)
{
	const char *css =
		"textview {\n"
		"	font-family: \"Monospace\", \"Noto Sans Mono\", \"DejaVu Sans Mono\", "
		"\"Noto Sans\", \"Noto Sans Devanagari\", \"Noto Sans Bengali\", "
		"\"Noto Sans Tamil\", \"Noto Sans Telugu\", \"Noto Sans Kannada\", "
		"\"Noto Sans Thai\", \"Noto Sans Ethiopic\", \"Noto Sans Arabic\", "
		"\"Noto Sans Hebrew\", \"Noto Sans Armenian\", \"Noto Sans Georgian\", "
		"\"Noto Sans Korean\", sans-serif;\n"
		"}\n";
	GtkCssProvider *provider = gtk_css_provider_new();

#if GTK_CHECK_VERSION(4, 12, 0)
	gtk_css_provider_load_from_string(provider, css);
#else
	gtk_css_provider_load_from_data(provider, css, -1);
#endif
	gtk_style_context_add_provider_for_display(gtk_widget_get_display(textView),
											   GTK_STYLE_PROVIDER(provider),
											   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(provider);
}

typedef struct
{
	GtkWidget *window;
	GtkWidget *entryPath;
	GtkWidget *btnFile;
	GtkWidget *btnFolder;
	GtkWidget *entryWords;
	GtkWidget *btnStart;
	GtkWidget *btnStop;
	GtkWidget *chkContains;
	GtkWidget *chkSentence;
	GtkWidget *labelStatus;
	GtkTextBuffer *buffer;
	vlcpdf_Context *ctx;
	gboolean bRunning;
	gboolean bStop;
} App;

static void AppendText(App *app, const char *text, size_t len)
{
	GtkTextIter end;

	gtk_text_buffer_get_end_iter(app->buffer, &end);
	gtk_text_buffer_insert(app->buffer, &end, text, (gint)len);
}

static void AppendString(App *app, const char *text)
{
	AppendText(app, text, strlen(text));
}

static void PumpEvents(void)
{
	while (g_main_context_pending(NULL))
		g_main_context_iteration(NULL, FALSE);
}

static void VLCPDF_CALL OnFileStart(void *user, const char *file)
{
	App *app = (App *)user;
	char *line = g_strdup_printf("\n=== %s ===\n", file);

	AppendString(app, line);
	g_free(line);
	PumpEvents();
}

static int VLCPDF_CALL OnPageText(void *user, const char *file, int32_t page, const char *text, size_t len)
{
	App *app = (App *)user;
	char *head = g_strdup_printf("\n--- page %d ---\n", (int)page);

	(void)file;
	AppendString(app, head);
	g_free(head);
	AppendText(app, text, len);

	PumpEvents();
	return app->bStop ? 1 : 0;
}

static int VLCPDF_CALL OnWordFound(void *user, const char *file, int32_t page, const char *word)
{
	App *app = (App *)user;
	uint32_t count = vlcpdf_GetLastMatchCount(app->ctx);
	char *line = g_strdup_printf("\xE2\x80\x8E  '%s' found on page %d (%u %s)\n",
								 word, (int)page, (unsigned)count, (1 == count) ? "occurrence" : "occurrences");

	(void)file;
	AppendString(app, line);
	g_free(line);

	PumpEvents();
	return app->bStop ? 1 : 0;
}

static void VLCPDF_CALL OnMessage(void *user, vlcpdf_MessageLevel level, const char *file, const char *message)
{
	App *app = (App *)user;
	const char *tag = (VLCPDF_MSG_ERROR == level) ? "ERROR" : (VLCPDF_MSG_WARNING == level) ? "WARNING"
																							: "INFO";
	char *line = g_strdup_printf("[%s] %s%s%s\n", tag, file ? file : "", (file && file[0]) ? ": " : "", message);

	AppendString(app, line);
	g_free(line);
	PumpEvents();
}

typedef struct
{
	gboolean done;
	gboolean accepted;
	GtkWidget *entry;
} PwdDialogState;

static void OnPwdOk(GtkWidget *w, gpointer data)
{
	PwdDialogState *st = (PwdDialogState *)data;
	(void)w;
	st->accepted = TRUE;
	st->done = TRUE;
}

static void OnPwdCancel(GtkWidget *w, gpointer data)
{
	PwdDialogState *st = (PwdDialogState *)data;
	(void)w;
	st->accepted = FALSE;
	st->done = TRUE;
}

static gboolean OnPwdCloseReq(GtkWindow *win, gpointer data)
{
	PwdDialogState *st = (PwdDialogState *)data;
	(void)win;
	st->accepted = FALSE;
	st->done = TRUE;
	return TRUE;
}

/* Modal popup asking the user password for encrypted PDFs. */
static int VLCPDF_CALL OnPassword(void *user, const char *file, const char *reason, char *out, size_t max, size_t *outLen)
{
	App *app = (App *)user;
	PwdDialogState st = {FALSE, FALSE, NULL};
	GtkWidget *dlg, *box, *lblFile, *lblReason, *btnBox, *btnCancel, *btnOk;
	char *base = g_path_get_basename(file ? file : "PDF");
	char *title = g_strdup_printf("Encrypted PDF: %s", base);
	int ret = 0;

	dlg = gtk_window_new();
	gtk_window_set_title(GTK_WINDOW(dlg), "Password Required");
	gtk_window_set_transient_for(GTK_WINDOW(dlg), GTK_WINDOW(app->window));
	gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
	gtk_window_set_resizable(GTK_WINDOW(dlg), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(dlg), 420, -1);

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_set_margin_start(box, 12);
	gtk_widget_set_margin_end(box, 12);
	gtk_widget_set_margin_top(box, 12);
	gtk_widget_set_margin_bottom(box, 12);
	gtk_window_set_child(GTK_WINDOW(dlg), box);

	lblFile = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(lblFile), 0.0f);
	gtk_label_set_wrap(GTK_LABEL(lblFile), TRUE);
	gtk_box_append(GTK_BOX(box), lblFile);

	if (reason && reason[0])
	{
		lblReason = gtk_label_new(reason);
		gtk_label_set_xalign(GTK_LABEL(lblReason), 0.0f);
		gtk_box_append(GTK_BOX(box), lblReason);
	}

	st.entry = gtk_password_entry_new();
	gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(st.entry), TRUE);
	gtk_box_append(GTK_BOX(box), st.entry);

	btnBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_widget_set_halign(btnBox, GTK_ALIGN_END);
	btnCancel = gtk_button_new_with_label("Cancel");
	btnOk = gtk_button_new_with_label("Unlock");
	gtk_widget_add_css_class(btnOk, "suggested-action");
	gtk_box_append(GTK_BOX(btnBox), btnCancel);
	gtk_box_append(GTK_BOX(btnBox), btnOk);
	gtk_box_append(GTK_BOX(box), btnBox);

	g_signal_connect(btnOk, "clicked", G_CALLBACK(OnPwdOk), &st);
	g_signal_connect(btnCancel, "clicked", G_CALLBACK(OnPwdCancel), &st);
	g_signal_connect(st.entry, "activate", G_CALLBACK(OnPwdOk), &st);
	g_signal_connect(dlg, "close-request", G_CALLBACK(OnPwdCloseReq), &st);

	gtk_window_present(GTK_WINDOW(dlg));
	gtk_widget_grab_focus(st.entry);

	while (!st.done)
		g_main_context_iteration(NULL, TRUE);

	if (st.accepted)
	{
		const char *pwd = gtk_editable_get_text(GTK_EDITABLE(st.entry));
		size_t len = pwd ? strlen(pwd) : 0;
		if (len > 0 && len < max)
		{
			memcpy(out, pwd, len + 1);
			if (outLen)
				*outLen = len;
			ret = 1;
		}
	}

	gtk_window_destroy(GTK_WINDOW(dlg));
	g_free(title);
	g_free(base);
	PumpEvents();
	return ret;
}

#if GTK_CHECK_VERSION(4, 10, 0)
static void ApplySelectedGFile(App *app, GFile *file)
{
	if (file)
	{
		char *path = g_file_get_path(file);
		if (path)
		{
			gtk_editable_set_text(GTK_EDITABLE(app->entryPath), path);
			g_free(path);
		}
		g_object_unref(file);
	}
}

static void OnOpenFileFinish(GObject *source, GAsyncResult *res, gpointer data)
{
	GError *err = NULL;
	GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, &err);
	g_clear_error(&err);
	ApplySelectedGFile((App *)data, file);
}

static void OnSelectFolderFinish(GObject *source, GAsyncResult *res, gpointer data)
{
	GError *err = NULL;
	GFile *file = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, &err);
	g_clear_error(&err);
	ApplySelectedGFile((App *)data, file);
}

static void OnBrowseFile(GtkButton *btn, gpointer data)
{
	App *app = (App *)data;
	GtkFileDialog *dialog = gtk_file_dialog_new();
	GtkFileFilter *filter = gtk_file_filter_new();
	GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
	(void)btn;

	gtk_file_dialog_set_title(dialog, "Select a PDF file");
	gtk_file_dialog_set_modal(dialog, TRUE);

	gtk_file_filter_set_name(filter, "PDF documents (*.pdf)");
	gtk_file_filter_add_pattern(filter, "*.pdf");
	gtk_file_filter_add_pattern(filter, "*.PDF");
	g_list_store_append(filters, filter);
	gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
	gtk_file_dialog_set_default_filter(dialog, filter);
	g_object_unref(filter);
	g_object_unref(filters);

	gtk_file_dialog_open(dialog, GTK_WINDOW(app->window), NULL, OnOpenFileFinish, app);
	g_object_unref(dialog);
}

static void OnBrowseFolder(GtkButton *btn, gpointer data)
{
	App *app = (App *)data;
	GtkFileDialog *dialog = gtk_file_dialog_new();
	(void)btn;

	gtk_file_dialog_set_title(dialog, "Select a folder (searched recursively)");
	gtk_file_dialog_set_modal(dialog, TRUE);

	gtk_file_dialog_select_folder(dialog, GTK_WINDOW(app->window), NULL, OnSelectFolderFinish, app);
	g_object_unref(dialog);
}
#else
static void OnChooserResponse(GtkNativeDialog *native, int response, gpointer data)
{
	App *app = (App *)data;
	if (response == GTK_RESPONSE_ACCEPT)
	{
		GFile *file = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(native));
		if (file)
		{
			char *path = g_file_get_path(file);
			if (path)
			{
				gtk_editable_set_text(GTK_EDITABLE(app->entryPath), path);
				g_free(path);
			}
			g_object_unref(file);
		}
	}
	g_object_unref(native);
}

static void OnBrowseFile(GtkButton *btn, gpointer data)
{
	App *app = (App *)data;
	GtkFileChooserNative *native;
	GtkFileFilter *filter;
	(void)btn;

	native = gtk_file_chooser_native_new("Select a PDF file", GTK_WINDOW(app->window),
										 GTK_FILE_CHOOSER_ACTION_OPEN, "_Open", "_Cancel");
	gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(native), FALSE);

	filter = gtk_file_filter_new();
	gtk_file_filter_set_name(filter, "PDF documents (*.pdf)");
	gtk_file_filter_add_pattern(filter, "*.pdf");
	gtk_file_filter_add_pattern(filter, "*.PDF");
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(native), filter);

	g_signal_connect(native, "response", G_CALLBACK(OnChooserResponse), app);
	gtk_native_dialog_show(GTK_NATIVE_DIALOG(native));
}

static void OnBrowseFolder(GtkButton *btn, gpointer data)
{
	App *app = (App *)data;
	GtkFileChooserNative *native;
	(void)btn;

	native = gtk_file_chooser_native_new("Select a folder (searched recursively)", GTK_WINDOW(app->window),
										 GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Select", "_Cancel");
	g_signal_connect(native, "response", G_CALLBACK(OnChooserResponse), app);
	gtk_native_dialog_show(GTK_NATIVE_DIALOG(native));
}
#endif

static void SetRunning(App *app, gboolean bRunning)
{
	app->bRunning = bRunning;
	gtk_widget_set_sensitive(app->btnStart, !bRunning);
	gtk_widget_set_sensitive(app->btnFile, !bRunning);
	gtk_widget_set_sensitive(app->btnFolder, !bRunning);
	gtk_widget_set_sensitive(app->btnStop, bRunning);
}

static void OnStart(GtkButton *button, gpointer data)
{
	App *app = (App *)data;
	const char *path = gtk_editable_get_text(GTK_EDITABLE(app->entryPath));
	const char *words = gtk_editable_get_text(GTK_EDITABLE(app->entryWords));
	vlcpdf_Status st;
	char *status;
	(void)button;

	if (app->bRunning)
		return;

	if (NULL == path || '\0' == path[0])
	{
		gtk_label_set_text(GTK_LABEL(app->labelStatus), "Enter or choose a PDF file or a folder.");
		return;
	}

	gtk_text_buffer_set_text(app->buffer, "", 0);
	app->bStop = FALSE;
	SetRunning(app, TRUE);
	gtk_label_set_text(GTK_LABEL(app->labelStatus), "Working...");
	PumpEvents();

	{
		gboolean bContains = gtk_check_button_get_active(GTK_CHECK_BUTTON(app->chkContains));
		vlcpdf_SetOptionInt(app->ctx, VLCPDF_OPT_MATCH_MODE, bContains ? VLCPDF_MATCH_CONTAINS : VLCPDF_MATCH_WORD);
	}

	if (VLCPDF_OK != (gtk_check_button_get_active(GTK_CHECK_BUTTON(app->chkSentence))
						  ? vlcpdf_SetSearchSentence(app->ctx, words)
						  : vlcpdf_SetSearchWords(app->ctx, words)))
	{
		gtk_label_set_text(GTK_LABEL(app->labelStatus), vlcpdf_GetLastError(app->ctx));
		SetRunning(app, FALSE);
		return;
	}

	vlcpdf_SetFileStartCallback(app->ctx, OnFileStart, app);
	vlcpdf_SetPageTextCallback(app->ctx, (words && words[0]) ? NULL : OnPageText, app);
	vlcpdf_SetWordFoundCallback(app->ctx, (words && words[0]) ? OnWordFound : NULL, app);

	st = vlcpdf_ProcessDirectory(app->ctx, path, 1);

	{
		int64_t done = 0, withErrors = 0, withWarnings = 0;
		vlcpdf_GetStats(app->ctx, &done, &withErrors, &withWarnings);
		status = g_strdup_printf("%s - %lld file(s), %lld with errors, %lld with warnings",
								 vlcpdf_StatusString(st), (long long)done, (long long)withErrors, (long long)withWarnings);
	}
	gtk_label_set_text(GTK_LABEL(app->labelStatus), status);
	g_free(status);

	SetRunning(app, FALSE);
}

static void OnStop(GtkButton *button, gpointer data)
{
	(void)button;
	((App *)data)->bStop = TRUE;
}

static void OnActivate(GtkApplication *gtkApp, gpointer data)
{
	App *app = (App *)data;
	GtkWidget *box, *pathRow, *row, *scrolled, *textView;

	app->window = gtk_application_window_new(gtkApp);
	gtk_window_set_title(GTK_WINDOW(app->window), "vlcpdftools (encrypted PDFs & chooser)");
	gtk_window_set_default_size(GTK_WINDOW(app->window), 820, 620);

	box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	gtk_widget_set_margin_start(box, 8);
	gtk_widget_set_margin_end(box, 8);
	gtk_widget_set_margin_top(box, 8);
	gtk_widget_set_margin_bottom(box, 8);
	gtk_window_set_child(GTK_WINDOW(app->window), box);

	pathRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	app->entryPath = gtk_entry_new();
	gtk_widget_set_hexpand(app->entryPath, TRUE);
	gtk_entry_set_placeholder_text(GTK_ENTRY(app->entryPath), "PDF file or folder (searched recursively)");
	app->btnFile = gtk_button_new_with_label("File...");
	app->btnFolder = gtk_button_new_with_label("Folder...");
	gtk_box_append(GTK_BOX(pathRow), app->entryPath);
	gtk_box_append(GTK_BOX(pathRow), app->btnFile);
	gtk_box_append(GTK_BOX(pathRow), app->btnFolder);
	gtk_box_append(GTK_BOX(box), pathRow);

	app->entryWords = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(app->entryWords), "Words to search, separated by spaces (empty: extract the text)");
	gtk_box_append(GTK_BOX(box), app->entryWords);

	row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	app->btnStart = gtk_button_new_with_label("Start");
	app->btnStop = gtk_button_new_with_label("Stop");
	app->chkContains = gtk_check_button_new_with_label("Contains (partial match)");
	app->chkSentence = gtk_check_button_new_with_label("Sentence");
	gtk_widget_set_sensitive(app->btnStop, FALSE);
	gtk_box_append(GTK_BOX(row), app->btnStart);
	gtk_box_append(GTK_BOX(row), app->btnStop);
	gtk_box_append(GTK_BOX(row), app->chkContains);
	gtk_box_append(GTK_BOX(row), app->chkSentence);
	gtk_box_append(GTK_BOX(box), row);

	scrolled = gtk_scrolled_window_new();
	gtk_widget_set_vexpand(scrolled, TRUE);
	textView = gtk_text_view_new();
	gtk_text_view_set_editable(GTK_TEXT_VIEW(textView), FALSE);
	gtk_text_view_set_monospace(GTK_TEXT_VIEW(textView), TRUE);
	gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(textView), GTK_WRAP_WORD_CHAR);
	app->buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(textView));
	ApplyTextViewFont(textView);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), textView);
	gtk_box_append(GTK_BOX(box), scrolled);

	app->labelStatus = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(app->labelStatus), 0.0f);
	gtk_box_append(GTK_BOX(box), app->labelStatus);

	g_signal_connect(app->btnFile, "clicked", G_CALLBACK(OnBrowseFile), app);
	g_signal_connect(app->btnFolder, "clicked", G_CALLBACK(OnBrowseFolder), app);
	g_signal_connect(app->btnStart, "clicked", G_CALLBACK(OnStart), app);
	g_signal_connect(app->btnStop, "clicked", G_CALLBACK(OnStop), app);
	g_signal_connect(app->entryPath, "activate", G_CALLBACK(OnStart), app);
	g_signal_connect(app->entryWords, "activate", G_CALLBACK(OnStart), app);

	gtk_window_present(GTK_WINDOW(app->window));
}

int main(int argc, char **argv)
{
	App app;
	GtkApplication *gtkApp;
	int status;

	memset(&app, 0, sizeof(app));

	if (VLCPDF_OK != vlcpdf_Init())
	{
		g_printerr("vlcpdf_Init failed\n");
		return 1;
	}

	app.ctx = vlcpdf_CreateContext();
	if (NULL == app.ctx)
	{
		g_printerr("vlcpdf_CreateContext failed\n");
		vlcpdf_Shutdown();
		return 1;
	}
	vlcpdf_SetMessageCallback(app.ctx, OnMessage, &app);
	vlcpdf_SetPasswordCallback(app.ctx, OnPassword, &app);

	gtkApp = gtk_application_new("org.vlcpdftools.example.advanced", APP_FLAGS);
	g_signal_connect(gtkApp, "activate", G_CALLBACK(OnActivate), &app);
	status = g_application_run(G_APPLICATION(gtkApp), argc, argv);
	g_object_unref(gtkApp);

	vlcpdf_DestroyContext(app.ctx);
	vlcpdf_Shutdown();

	return status;
}
