# Form browser configuration storage

For buffer and name/value stores the browser obtains a committed snapshot
through ConfigRouting and ConfigAccess ExtractConfig before accepting edits.
Questions hold the edit values. An invalid or failed extraction fails SendForm
without making the storage editable.
Overlapping buffer questions and name/value questions with the same name share
their edits. Repeated name/value declarations must agree on width and string
representation; incompatible declarations are rejected during extraction.

Submit builds a snapshot of the entire storage, starting with committed data
and overlaying the selected dirty questions. ConfigRouting passes this snapshot
to ConfigAccess RouteConfig. A successful route replaces the committed snapshot;
only questions whose revisions still match are marked clean. A later edit
therefore remains dirty, and subsequent queued submissions run in order.
On failure the browser retains both its previous committed snapshot and the
dirty edits and returns the error from SendForm. Discard restores the committed
values without calling RouteConfig.
When the same caller reopens the same formset after a route failure, the
browser extracts fresh committed data and restores compatible dirty edits for
resubmission, even if the provider already wrote the same values.

The browser cannot undo side effects performed by a guest driver before its
RouteConfig returns, including a write followed by an error or session teardown.
The driver's own storage and error handling determine those external effects.
