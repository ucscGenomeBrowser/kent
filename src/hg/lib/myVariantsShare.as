table myVariantsShares
"The one share link of a My Annotations project, and what a stranger who opens it may do."
    (
    uint id;           "Auto-increment primary key"
    string ownerUser;  "Login of the project's owner"
    string shareToken; "48-char URL-safe token; identifies the project in the link"
    uint projectId;    "myVariantsProjects.id of the shared project"
    ubyte permission;  "What anyone with the link may do when not restricted: 0=view, 1=edit"
    string createdAt;  "Timestamp of creation"
    ubyte restricted;  "1 = only the owner and people in sharedAccess may open the link"
    )
