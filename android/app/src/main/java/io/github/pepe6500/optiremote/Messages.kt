package io.github.pepe6500.optiremote

import android.content.Context

/** 접속하지 못한 까닭을 쉬운 말로 바꾼다. */
fun Context.explain(result: Login, address: Address): String {
    val where = address.brief
    return when (result) {
        is Login.Ok -> ""
        is Login.Limited -> resources.getQuantityString(R.plurals.error_limited, result.seconds, result.seconds)
        Login.WrongCode -> getString(R.string.error_code)
        Login.NotOptiRemote -> getString(R.string.error_not_optiremote, where)
        Login.DirectOff -> getString(R.string.error_direct_off)
        Login.NoAnswer -> getString(if (address.https) R.string.error_no_answer_tailscale else R.string.error_no_answer, where)
        Login.Refused -> getString(R.string.error_refused, where)
        Login.UnknownName -> getString(if (address.https) R.string.error_name_tailscale else R.string.error_name, where)
    }
}
