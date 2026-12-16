table sharedAccess
"One person's access to one shared thing, such as a My Annotations track."
    (
    uint id;             "Auto-increment primary key"
    string resourceType; "What kind of thing is shared, e.g. myVariants"
    string resourceId;   "Which one, in the terms of resourceType, e.g. a project id"
    string granteeType;  "Who the grantee is: user for a login"
    string grantee;      "The login given access"
    ubyte permission;    "0=view, 1=edit"
    string grantedBy;    "Login of the person who gave the access"
    string createdAt;    "Timestamp of creation"
    )
